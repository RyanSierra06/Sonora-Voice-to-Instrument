#include "editor/core/MainComponent.h"
#include "app/ViewManager.h"
#include "project/ProjectManager.h"
#include "common/ColorPalette.h"
#include "common/TitleLogo.h"
#include "editor/effects/FLStudioEffectsDialog.h"
#include "fx/effects/ReverbEffect.h"
#include "fx/effects/DelayEffect.h"
#include "fx/effects/PitchShiftEffect.h"
#include "fx/effects/CompressorEffect.h"
#include "fx/effects/EqualizerEffect.h"
#include "fx/effects/ChorusEffect.h"
#include "fx/effects/DistortionEffect.h"
#include "fx/effects/FilterEffect.h"
#include "fx/effects/LimiterEffect.h"
#include "fx/effects/NoiseGateEffect.h"
#include "fx/CppFxChain.h"
#include <signalsmith-stretch.h>
#include <juce_gui_basics/juce_gui_basics.h>
#include <portaudio.h>
#include <algorithm>
#include <cmath>
#include <iomanip>
#include <sstream>
#include <functional>
#include "editor/internal/EditorColors.h"
#include "editor/internal/AudioMath.h"
#include "editor/internal/FadeGeometry.h"
#include "editor/internal/FxNames.h"
#include "editor/internal/DAWLookAndFeel.h"

void WaveformComponent::mouseUp(const juce::MouseEvent& e) {
    // Per-note pitch drag completion: commit the final pitch (queues the re-render).
    if (noteDragIndex >= 0 && noteEditClipIndex >= 0) {
        if (onNoteEdited && clips && noteEditClipIndex < static_cast<int>(clips->size())) {
            const auto& clip = (*clips)[noteEditClipIndex];
            if (noteDragIndex < static_cast<int>(clip.detectedNotes.size())) {
                int finalPitch = clip.detectedNotes[noteDragIndex].midiPitch;
                onNoteEdited(noteEditClipIndex, noteDragIndex, finalPitch, false /*commit*/);
            }
        }
        noteDragIndex = -1;
        noteDragEngaged = false;
        repaint();
        return;
    }

    // Handle volume-envelope breakpoint drag completion (finalize -> re-render). A lingering
    // sentinel (a pinned edge pressed but never dragged) just resets — no bake happened, so the
    // section stays un-touched and re-expand still restores the original curve. Entered for ANY
    // live gesture state (drag index, edge flag, or dirty flag): a drag whose index died
    // mid-gesture must still flush its mutations to the player and reset the edge-gesture flags,
    // else the audible envelope goes stale behind the dots and the stale flags replay the old
    // drag-the-edge-off-the-edge behavior on the next grab.
    if ((envelopeDragPointIndex != -1 || envelopeEdgeDrag != 0 || envelopeGestureDirty)
        && envelopeEditClipIndex >= 0) {
        bool committed = false;
        if (envelopeDragPointIndex >= 0 && onEnvelopeChange && clips
            && envelopeEditClipIndex < static_cast<int>(clips->size())) {
            const auto& clip = (*clips)[envelopeEditClipIndex];
            if (envelopeDragPointIndex < static_cast<int>(clip.volumeEnvelope.size())) {
                const auto& p = clip.volumeEnvelope[envelopeDragPointIndex];
                onEnvelopeChange(envelopeEditClipIndex, envelopeDragPointIndex,
                                 p.sampleOffset, p.gain, 0 /*move*/, false);
                committed = true;
            }
        }
        // Dead-index gesture that still mutated the envelope: no-op flush (a pointIndex -1 move
        // changes nothing) so the !isDragging tail runs — player rebuild, reset-chip refresh,
        // undo drag-latch reset — syncing the backend to whatever the dots already show.
        if (!committed && envelopeGestureDirty && onEnvelopeChange)
            onEnvelopeChange(envelopeEditClipIndex, -1, 0, 0.0f, 0 /*move*/, false);
        envelopeDragPointIndex = -1;
        envelopeDragNeedsBake = false;
        envelopeEdgeDrag = 0;
        envelopeEdgeSpawned = false;
        envelopeGestureDirty = false;
        repaint();
        if (onEnvelopeVisualChanged) onEnvelopeVisualChanged();   // dot returns to normal -> refresh the on-top layer
        return;
    }

    // Handle fade-dot drag completion (finalize -> re-render at the committed length/gain).
    if (fadeDragHandle >= 0 && fadeEditClipIndex >= 0) {
        if (onFadeChange && clips && fadeEditClipIndex < static_cast<int>(clips->size())) {
            const auto& clip = (*clips)[fadeEditClipIndex];
            if (fadeDragHandle >= 2) {
                // Mid dot: finalize at the CURRENT mid control point (action 5) to trigger the rebuild.
                const int   midBase = (fadeDragHandle == 2) ? clip.fadeInMidBase : clip.fadeOutMidBase;
                const float midGain = (fadeDragHandle == 2) ? clip.fadeInMidGain : clip.fadeOutMidGain;
                onFadeChange(fadeEditClipIndex, fadeDragHandle, midBase, 5 /*finalize mid*/, false,
                             static_cast<int>(std::lround(midGain * 1000.0f)));
            } else {
                // Finalize the length dot from the RELEASE cursor (not the last sparse drag sample) so a
                // fast flick is deterministic, and SNAP to a clean rest if the dot lands within ~a dot
                // radius of its outer edge — so a fast cross-and-back can't leave a stale small slanted
                // fade with a draggable dot. Mirrors the mouseDrag dispatch (create vs delta).
                const int len = static_cast<int>(clip.data.size());
                const int topMilli = juce::jlimit(0, 1000, static_cast<int>(std::lround(
                    (fadeDragOrigTopGain + (fadeYToGain(static_cast<float>(e.y)) - fadeDragGrabGain)) * 1000.0f)));
                const double pxPerSample = clip.renderScale() * (120.0 / 44100.0);
                const int magnet = (pxPerSample > 1e-9) ? static_cast<int>(std::ceil(kFadeHandleR / pxPerSample)) : 0;
                const bool existsNow = (fadeDragHandle == 0) ? clip.hasFadeIn() : clip.hasFadeOut();
                if (!fadeDragExisted || !existsNow) {                     // action 0 (create / re-create after a collapse)
                    const int visOff = juce::jlimit(0, std::max(0, len), envelopeXToOffset(clip, e.x) - clip.dataSrcOffset);
                    int newLen = std::max(0, (fadeDragHandle == 0) ? visOff : (len - visOff));
                    if (newLen < magnet) newLen = 0;                     // magnetic: snap to rest at the edge
                    onFadeChange(fadeEditClipIndex, fadeDragHandle, newLen, 0 /*create: length+top*/, false, topMilli);
                } else {                                                 // action 6 (delta-edit existing fade)
                    const int delta = envelopeXToOffset(clip, e.x) - envelopeXToOffset(clip, fadeDragGrabX);
                    int newInnerBase = fadeDragOrigInnerBase + delta;
                    if (fadeDragHandle == 0) { if (newInnerBase - clip.fadeInStartBase < magnet) newInnerBase = clip.fadeInStartBase; }
                    else                     { if (clip.fadeOutEndBase - newInnerBase < magnet) newInnerBase = clip.fadeOutEndBase; }
                    onFadeChange(fadeEditClipIndex, fadeDragHandle, newInnerBase, 6 /*finalize inner base*/, false, topMilli);
                }
            }
        }
        fadeDragHandle = -1;
        repaint();
        if (onFadeVisualChanged) onFadeVisualChanged();   // dot returns to normal -> refresh the on-top layer
        return;
    }

    // Handle resize completion
    if (resizingClipIndex >= 0) {
        if (!clips || resizingClipIndex < 0 || resizingClipIndex >= static_cast<int>(clips->size())) {
            resizingClipIndex = -1;
            setMouseCursor(juce::MouseCursor::NormalCursor);
            return;
        }
        
        const auto& clip = (*clips)[resizingClipIndex];
        if (clip.data.empty()) {
            resizingClipIndex = -1;
            setMouseCursor(juce::MouseCursor::NormalCursor);
            return;
        }
        
        // Calculate final position
        int newSamplePosition = static_cast<int>(e.x / PIXELS_PER_SAMPLE);
        newSamplePosition = std::max(0, newSamplePosition);
        
        int newStartPosition = originalResizeStartPosition;
        int newLength = originalResizeLength;
        
        // Get resize edge from member variable
        bool isRightEdge = resizeEdge;
        
        // WaveformComponent calculates approximate bounds - onClipResize handles actual extension logic
        // We allow a wide range here to enable extension, and onClipResize will clamp to proper limits
        
        // Mouse positions/spans here are timeline (render) samples; onClipResize works in
        // base-`data` samples. Convert span -> base with ×playbackSpeed (no-op at speed 1.0).
        const double sp = clip.playbackSpeed;
        const int originalResizeRenderLen =
            static_cast<int>(std::lround(originalResizeLength / sp));  // timeline span at resize start
        if (isRightEdge) {
            // RIGHT EDGE: Start stays same, end follows mouse
            int currentStart = clip.startPosition;
            int newEndPosition = newSamplePosition;
            int newRenderLen = newEndPosition - currentStart;             // timeline samples
            newLength = static_cast<int>(std::lround(newRenderLen * sp)); // -> base samples

            // Allow wide range for extension - onClipResize will clamp to maxExtendableLength
            // Use original length if available, otherwise allow 2x current length for extension
            int maxLength = clip.hasOriginalState() ? clip.getOriginalLength() : originalResizeLength * 2;
            newLength = std::max(1, std::min(maxLength, newLength));
            newStartPosition = currentStart; // Start doesn't change
        } else {
            // LEFT EDGE: Start follows mouse, end stays fixed (timeline).
            int fixedEnd = originalResizeStartPosition + originalResizeRenderLen;  // timeline

            // Allow wide range for extension - onClipResize will handle boundary enforcement
            int maxLength = clip.hasOriginalState() ? clip.getOriginalLength() : originalResizeLength * 2;  // base
            int maxRenderLen = static_cast<int>(std::lround(maxLength / sp));        // timeline span
            int minStart = std::max(0, fixedEnd - maxRenderLen);

            // New start position from mouse (timeline)
            newStartPosition = newSamplePosition;
            newStartPosition = std::max(minStart, std::min(fixedEnd - 1, newStartPosition));

            // Calculate length from fixed end (timeline span -> base samples)
            int newRenderLen = fixedEnd - newStartPosition;
            newLength = std::max(1, static_cast<int>(std::lround(newRenderLen * sp)));
        }

        // Finalize the resize - pass the resizeEdge information
        if (onClipResize) {
            try {
                onClipResize(resizingClipIndex, newStartPosition, newLength, false, resizeEdge); // false = resize ended
            } catch (...) {
                // If callback fails, just reset state
            }
        }
        
        // Reset resize state FIRST before repaint to ensure highlight clears
        resizingClipIndex = -1;
        resizeEdge = false;
        resizeStartX = 0;
        originalResizeStartPosition = 0;
        originalResizeLength = 0;
        originalResizeData.clear();
        smoothedResizePosition = 0;
        lastResizePosition = 0;

        // Force repaint to clear highlight immediately
        setMouseCursor(juce::MouseCursor::NormalCursor);
        repaint();
        
        // Also trigger parent repaint to ensure all views update
        if (auto* parent = getParentComponent()) {
            parent->repaint();
        }
        
        return;
    }
    
    // If we were waiting for drag to start but mouse was released before crossing the drag threshold,
    // just clean up (playhead was already updated by PlayheadOverlay)
    if (pendingDragClipIndex >= 0 && !dragReady) {
        // Mouse released before drag started - just clean up
        pendingDragClipIndex = -1;
        dragReady = false;
        setMouseCursor(juce::MouseCursor::NormalCursor);
        
        // Don't forward to parent - would create circular loop
        // Playhead was already updated by PlayheadOverlay
        repaint();
        return;
    }
    
    if (draggingClipIndex >= 0) {
        // Reset cursor
        setMouseCursor(juce::MouseCursor::NormalCursor);
        
        // Update final drag position based on mouse release position
        int finalPosition = static_cast<int>((e.x - dragOffsetX) / PIXELS_PER_SAMPLE);
        finalPosition = std::max(0, finalPosition);
        dragPosition = finalPosition;
        
        // Finalize the drag - pass the final position
        if (onClipDrag) {
            try {
                onClipDrag(draggingClipIndex, finalPosition, false); // false = drag ended
            } catch (...) {
                // If callback fails, just reset state
            }
        }
        
        draggingClipIndex = -1;
        pendingDragClipIndex = -1;
        dragReady = false;
        dragPosition = 0;
        dragStartX = 0;
        dragStartPosition = 0;
        dragOffsetX = 0;
        smoothedDragPosition = 0;
        smoothedDragInitialized = false; // Reset for next drag
        repaint();
    }
}

void WaveformComponent::mouseExit(const juce::MouseEvent& e) {
    bool needsRepaint = false;

    if (hoveredClipIndex != -1) {
        hoveredClipIndex = -1;
        needsRepaint = true;
    }

    // Clear envelope breakpoint hover on exit (but keep edit mode / active drag intact)
    if (envelopeHoveredPointIndex != -1 && envelopeDragPointIndex < 0) {
        envelopeHoveredPointIndex = -1;
        needsRepaint = true;
        if (onEnvelopeVisualChanged) onEnvelopeVisualChanged();   // clear the hover highlight on the on-top layer
    }

    // Reset pending drag if mouse exits (but only if drag hasn't started and we're not resizing)
    if (pendingDragClipIndex >= 0 && !dragReady && draggingClipIndex < 0 && resizingClipIndex < 0) {
        pendingDragClipIndex = -1;
        dragReady = false;
        setMouseCursor(juce::MouseCursor::NormalCursor);
        needsRepaint = true;
    }

    // Reset resize if mouse exits (but only if resize hasn't started)
    if (resizingClipIndex >= 0) {
        // Don't reset resize on mouse exit - let mouseUp handle it
        // This allows dragging outside the component while resizing
    }

    if (needsRepaint) {
        repaint();
    }
}
