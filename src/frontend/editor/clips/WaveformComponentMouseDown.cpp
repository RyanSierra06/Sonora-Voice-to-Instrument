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

void WaveformComponent::mouseMove(const juce::MouseEvent& e) {
    if (recording) {
        setMouseCursor(juce::MouseCursor::NormalCursor);
        return;
    }
    
    // If we're currently resizing, keep the resize cursor
    if (resizingClipIndex >= 0) {
        setMouseCursor(juce::MouseCursor::LeftRightResizeCursor);
        return;
    }

    // Volume-envelope editor: hover feedback while a clip's inline editor is active.
    // Over a breakpoint -> move cursor; anywhere else inside the clip -> crosshair (add).
    if (envelopeEditClipIndex >= 0) {
        int hit = getEnvelopePointAtPosition(e.x, e.y, envelopeEditClipIndex);
        if (hit != envelopeHoveredPointIndex) {
            envelopeHoveredPointIndex = hit;
            repaint();
            if (onEnvelopeVisualChanged) onEnvelopeVisualChanged();   // refresh the on-top dot layer's hover highlight
        }
        if (hit >= 0) {
            setMouseCursor(juce::MouseCursor::UpDownLeftRightResizeCursor);
            return;
        }
        if (isXInEnvelopeEditClip(e.x)) {
            setMouseCursor(juce::MouseCursor::CrosshairCursor); // click to add a point
            return;
        }
        // Outside the editing clip — fall through to normal cursor handling.
    }

    // Fade editor: hover feedback while a clip's inline fade editor is active. Over a length dot
    // (0/1) -> 4-way resize (it drags in both axes); over a mid curve dot (2/3) -> up/down; else normal.
    if (fadeEditClipIndex >= 0) {
        int hit = getFadeHandleAtPosition(e.x, e.y, fadeEditClipIndex);
        if (hit != fadeHoveredHandle) {
            fadeHoveredHandle = hit;
            repaint();
            if (onFadeVisualChanged) onFadeVisualChanged();   // refresh the on-top dot layer's hover highlight
        }
        setMouseCursor(hit < 0  ? juce::MouseCursor::NormalCursor
                     : hit < 2  ? juce::MouseCursor::UpDownLeftRightResizeCursor
                                : juce::MouseCursor::UpDownResizeCursor);
        return;
    }

    // Per-note editor: hover feedback while a clip's inline note editor is active.
    // Over a note bar -> up/down (pitch) cursor; otherwise the normal cursor.
    if (noteEditClipIndex >= 0) {
        int hit = getNoteAtPosition(e.x, e.y, noteEditClipIndex);
        if (hit != noteHoveredIndex) { noteHoveredIndex = hit; repaint(); }
        setMouseCursor(hit >= 0 ? juce::MouseCursor::UpDownResizeCursor
                                : juce::MouseCursor::NormalCursor);
        return;
    }

    // Check if mouse is near a clip edge for resizing (nearest edge across all clips; a shared
    // boundary between two adjacent cut clips is split by cursor side so both edges are reachable).
    {
        int edgeClip = -1, edgeType = -1;
        if (findResizeEdge(e.x, edgeClip, edgeType)) {
            setMouseCursor(juce::MouseCursor::LeftRightResizeCursor);
            return;
        }
    }

    // Not near an edge - use normal cursor
    setMouseCursor(juce::MouseCursor::NormalCursor);
    
    // Don't update hover state - we don't want hover highlighting
    // Only highlight on press-and-hold
    hoveredClipIndex = -1;
}

void WaveformComponent::mouseDown(const juce::MouseEvent& e) {
    if (recording) return;

    // Safety check: ensure clips pointer is valid
    if (!clips) {
        return;
    }

    // Check for right-click (context menu)
    // Use isRightButtonDown() instead of isPopupMenu() to allow Control+click for dragging on Mac
    // isPopupMenu() returns true for both right-click AND Control+click on macOS
    if (e.mods.isRightButtonDown()) {
        // In envelope edit mode, right-clicking a breakpoint deletes it (instead of
        // opening the menu). Anywhere else, fall through to the normal context menu.
        if (envelopeEditClipIndex >= 0) {
            int hit = getEnvelopePointAtPosition(e.x, e.y, envelopeEditClipIndex);
            if (hit >= 0) {
                if (onEnvelopeChange)
                    onEnvelopeChange(envelopeEditClipIndex, hit, 0, 0.0f, 2 /*delete*/, false);
                envelopeHoveredPointIndex = -1;
                envelopeSelectedPointIndex = -1;
                return;
            }
        }
        int clickedClip = getClipIndexAtPosition(e.x);
        if (clickedClip >= 0 && onClipContextMenu) {
            onClipContextMenu(clickedClip, e.getScreenPosition());
        }
        return;
    }

    // Volume-envelope editor (left-click): drag an existing breakpoint, click anywhere
    // inside the clip to add a new point, or click outside the clip to exit edit mode.
    if (envelopeEditClipIndex >= 0) {
        int hit = getEnvelopePointAtPosition(e.x, e.y, envelopeEditClipIndex);
        if (hit >= 0) {
            // Double-click a dot to remove it; a single click selects + grabs it to drag.
            if (e.getNumberOfClicks() >= 2) {
                if (onEnvelopeChange)
                    onEnvelopeChange(envelopeEditClipIndex, hit, 0, 0.0f, 2 /*delete*/, false);
                envelopeDragPointIndex = -1;
                envelopeHoveredPointIndex = -1;
                envelopeSelectedPointIndex = -1;
                return;
            }
            envelopeDragPointIndex = hit;
            envelopeSelectedPointIndex = hit;  // clicking a dot selects it (Delete targets it)
            // If this is a window-EDGE point (at W0/W1), remember it: dragging it INWARD should spawn
            // a NEW dot (leaving the edge anchored) rather than dragging the edge off the edge, which
            // makes the edge appear to follow via the envelope's flat-hold. A pure up/down drag still
            // adjusts this edge point's own height in place.
            {
                const auto& c = (*clips)[envelopeEditClipIndex];
                const int W0 = c.dataSrcOffset;
                const int W1 = c.dataSrcOffset + std::max(0, static_cast<int>(c.data.size()) - 1);
                const int off = (hit < static_cast<int>(c.volumeEnvelope.size()))
                              ? c.volumeEnvelope[hit].sampleOffset : -1;
                envelopeEdgeDrag = (W1 > W0 && off == W0) ? 1 : (W1 > W0 && off == W1) ? 2 : 0;
            }
            // Fresh gesture: no stale edge-spawn / bake / dirty state may leak in from a previous
            // drag (a dead gesture skipping mouseUp used to leave envelopeEdgeSpawned=true, making
            // the next edge grab start in State B and drag the edge dot itself off the edge).
            envelopeEdgeSpawned = false;
            envelopeDragNeedsBake = false;
            envelopeGestureDirty = false;
            setMouseCursor(juce::MouseCursor::UpDownLeftRightResizeCursor);
            return;
        }
        // Grab a "pinned" window-edge dot (only present after a cut/trim, when that edge has no
        // real point). We mark it with a sentinel and defer baking to the first real drag — a
        // press that never moves won't bake, so re-expand still restores the original curve.
        int edge = getEnvelopeEdgeHandleAtPosition(e.x, e.y, envelopeEditClipIndex);
        if (edge >= 0) {
            envelopeDragPointIndex = (edge == 0) ? kEnvEdgeLeft : kEnvEdgeRight;
            envelopeDragNeedsBake = true;
            envelopeEdgeDrag = (edge == 0) ? 1 : 2;   // pinned edge = an edge drag too
            envelopeEdgeSpawned = false;              // fresh gesture — no stale spawn state
            envelopeGestureDirty = false;
            setMouseCursor(juce::MouseCursor::UpDownLeftRightResizeCursor);
            return;
        }
        if (isXInEnvelopeEditClip(e.x)) {
            const auto& clip = (*clips)[envelopeEditClipIndex];
            float clipHeight = getHeight() - 4.0f;
            int addOffset = envelopeXToOffset(clip, e.x);
            float gain = envelopeYToGain(e.y, 2.0f, clipHeight);

            // A click AT the edge X must NOT stack a 2nd dot on the edge — route it into the same
            // edge-drag state as grabbing the edge dot. (The press reached here only because it was
            // too far vertically for the 22px grab radius; detect the edge by X alone.) EDGE_CLICK_PX
            // matches the drag's SPAWN_PX edge zone.
            {
                const int W0 = clip.dataSrcOffset;
                const int W1 = clip.dataSrcOffset + std::max(0, static_cast<int>(clip.data.size()) - 1);
                const float clipStartX = clip.startPosition * PIXELS_PER_SAMPLE;
                const float clipEndX   = clipStartX + clip.getRenderLength() * PIXELS_PER_SAMPLE;
                const float EDGE_CLICK_PX = 8.0f;
                int edgeSide = 0;
                if (W1 > W0) {
                    if (e.x - clipStartX <= EDGE_CLICK_PX)      edgeSide = 1;
                    else if (clipEndX - e.x <= EDGE_CLICK_PX)   edgeSide = 2;
                }
                if (edgeSide != 0) {
                    const int edgeOff = (edgeSide == 1) ? W0 : W1;
                    int edgeIdx = -1;
                    for (int i = 0; i < static_cast<int>(clip.volumeEnvelope.size()); ++i)
                        if (clip.volumeEnvelope[i].sampleOffset == edgeOff) { edgeIdx = i; break; }
                    if (edgeIdx >= 0) {
                        // Move the ONE real edge dot to the clicked height (X-locked) and arm the
                        // reversible gesture so a follow-up drag can pull a new dot out / push it in.
                        if (onEnvelopeChange) {
                            onEnvelopeChange(envelopeEditClipIndex, edgeIdx, edgeOff, gain, 0 /*move*/, true);
                            envelopeGestureDirty = true;
                        }
                        envelopeDragPointIndex = edgeIdx;
                        envelopeSelectedPointIndex = edgeIdx;
                        envelopeEdgeDrag = edgeSide;
                        envelopeEdgeSpawned = false;
                        envelopeDragNeedsBake = false;
                    } else {
                        // No real edge point (pinned/cut edge): arm the pinned grab like the branch
                        // above — NO add, so nothing stacks beside the pinned dot. A bare release
                        // won't bake (re-expand preserved); a drag bakes + commits via the edge block.
                        envelopeDragPointIndex = (edgeSide == 1) ? kEnvEdgeLeft : kEnvEdgeRight;
                        envelopeDragNeedsBake = true;
                        envelopeEdgeDrag = edgeSide;
                        envelopeEdgeSpawned = false;
                        envelopeGestureDirty = false;
                    }
                    setMouseCursor(juce::MouseCursor::UpDownLeftRightResizeCursor);
                    return;
                }
            }

            if (onEnvelopeChange)
                onEnvelopeChange(envelopeEditClipIndex, -1, addOffset, gain, 1 /*add*/, false);
            // Re-resolve the new point so the same gesture can drag it immediately.
            envelopeDragPointIndex = getEnvelopePointAtPosition(e.x, e.y, envelopeEditClipIndex);
            envelopeSelectedPointIndex = envelopeDragPointIndex;  // the new dot is selected
            envelopeEdgeDrag = 0;  // a freshly-added interior dot, not an edge drag
            envelopeEdgeSpawned = false;
            envelopeGestureDirty = false;  // the add above already rebuilt (isDragging=false)
            setMouseCursor(juce::MouseCursor::UpDownLeftRightResizeCursor);
            return;
        }
        // Clicked outside the editing clip -> finish editing (MainComponent cleans up a
        // flat baseline and clears edit mode) and CONSUME the click: this first press only
        // closes the editor; a second click is needed to select/move anything.
        if (onEnvelopeChange)
            onEnvelopeChange(envelopeEditClipIndex, -1, 0, 0.0f, 3 /*finish*/, false);
        envelopeEditClipIndex = -1;
        envelopeDragPointIndex = -1;
        envelopeDragNeedsBake = false;
        envelopeEdgeDrag = 0;
        envelopeEdgeSpawned = false;
        envelopeGestureDirty = false;
        envelopeHoveredPointIndex = -1;
        envelopeSelectedPointIndex = -1;
        repaint();
        return;
    }

    // Fade editor (left-click): grab a dot to drag it; click inside the clip off a dot does nothing
    // (stays editing); click outside the clip exits. Length dots (0/1) drag in both axes (X = length,
    // Y = completion gain); mid dots (2/3) drag vertically to shape the curve.
    if (fadeEditClipIndex >= 0) {
        int hit = getFadeHandleAtPosition(e.x, e.y, fadeEditClipIndex);
        if (hit >= 0) {
            fadeDragHandle = hit;
            // Snapshot the grabbed fade's authored state so the drag applies as a DELTA from here
            // (click = no-op; cut-off fade keeps its off-screen anchor; uncut fade == absolute).
            if (clips && fadeEditClipIndex < static_cast<int>(clips->size())) {
                const auto& clip = (*clips)[fadeEditClipIndex];
                const bool isIn = (hit == 0 || hit == 2);
                const int  clen = static_cast<int>(clip.data.size());
                fadeDragGrabX         = e.x;
                fadeDragExisted       = isIn ? clip.hasFadeIn() : clip.hasFadeOut();
                fadeDragOrigInnerBase = isIn ? clip.fadeInEndBase : clip.fadeOutStartBase;  // length dot
                fadeDragOrigTopGain   = isIn ? clip.fadeInTopGain : clip.fadeOutTopGain;
                fadeDragOrigMidBase   = isIn ? clip.fadeInMidBase : clip.fadeOutMidBase;    // mid dot
                fadeDragOrigMidGain   = isIn ? clip.fadeInMidGain : clip.fadeOutMidGain;
                fadeDragGrabGain      = fadeYToGain(static_cast<float>(e.y));
                // Does the grabbed fade have ANY off-screen anchor (so a dot is pinned at the window
                // edge / the bottom lives off-screen)? If so, the first real drag BAKES it fully
                // in-window so it un-sticks and the bottom comes to the corner — overwriting the
                // off-screen part (extend-back-out then won't re-expand; extending BEFORE editing does).
                fadeDragBaked = false;
                fadeDragNeedsBake = isIn ? (clip.fadeInStartBase  < clip.dataSrcOffset
                                            || clip.fadeInEndBase  > clip.dataSrcOffset + clen)
                                         : (clip.fadeOutEndBase    > clip.dataSrcOffset + clen
                                            || clip.fadeOutStartBase < clip.dataSrcOffset);
            }
            setMouseCursor(hit < 2 ? juce::MouseCursor::UpDownLeftRightResizeCursor
                                   : juce::MouseCursor::UpDownResizeCursor);
            repaint();
            if (onFadeVisualChanged) onFadeVisualChanged();   // grabbed dot grows -> refresh the on-top layer
            return;
        }
        if (isXInFadeEditClip(e.x))
            return;  // press in the clip body — keep editing, do nothing
        // Off the editing clip -> finish and CONSUME the click (first press only closes the
        // editor; a second click is needed to select/move anything).
        if (onFadeChange)
            onFadeChange(fadeEditClipIndex, -1, 0, 3 /*finish*/, false, -1);
        fadeEditClipIndex = -1;
        fadeDragHandle = -1;
        fadeHoveredHandle = -1;
        repaint();
        return;
    }

    // Per-note editor (left-click): grab a note bar to drag its pitch; click inside the
    // clip but off a note just deselects; click outside the clip exits the editor.
    if (noteEditClipIndex >= 0) {
        int hit = getNoteAtPosition(e.x, e.y, noteEditClipIndex);
        if (hit >= 0) {
            noteDragIndex = hit;
            noteSelectedIndex = hit;
            // Anchor the (possible) pitch drag at the PRESS: pitch edits apply as a delta from
            // the note's own pitch, and only once the cursor leaves the dead zone (mouseDrag) —
            // so a bare click, even off the bar's center row, just listens and never re-pitches.
            noteDragGrabY = e.y;
            noteDragGrabPitch = (hit < static_cast<int>((*clips)[noteEditClipIndex].detectedNotes.size()))
                              ? (*clips)[noteEditClipIndex].detectedNotes[hit].midiPitch : 60;
            noteDragEngaged = false;
            // Audition the note at its current pitch AND prime the drag-preview cache. Fires on a
            // plain click too, so clicking a note plays it back in the clip's instrument/voice.
            if (onNotePreview && clips && hit < static_cast<int>((*clips)[noteEditClipIndex].detectedNotes.size()))
                onNotePreview(noteEditClipIndex, hit,
                              (*clips)[noteEditClipIndex].detectedNotes[hit].midiPitch, true /*gestureStart*/);
            setMouseCursor(juce::MouseCursor::UpDownResizeCursor);
            return;
        }
        // MOVE-intent click: clearly above/below a bar (the listen halo missed) but within its
        // horizontal span — the user is aiming a new pitch row, old-style. Snap the note to the
        // clicked row, audition the NEW pitch, and seed the drag pre-engaged so the same press
        // can keep dragging from that row. (Near-the-bar clicks stay listen-only above.)
        int moveHit = getNoteMoveTargetAtPosition(e.x, e.y, noteEditClipIndex);
        if (moveHit >= 0 && clips
            && moveHit < static_cast<int>((*clips)[noteEditClipIndex].detectedNotes.size())) {
            const auto& clip = (*clips)[noteEditClipIndex];
            float clipHeight = getHeight() - 4.0f;
            int lo = 0, hi = 127;
            noteEditPitchRange(clip, lo, hi);
            // The click's absolute row, mapped back to the unshifted midiPitch domain.
            const int newPitch = noteYToPitch(e.y, lo, hi, 2.0f, clipHeight)
                               - clip.totalNoteShiftSemis();
            // Audition BEFORE mutating: gestureStart primes the voice-shift base from the
            // note's CURRENT pitch, so the target row sounds right on voice tracks too. The
            // move below dedups its own audition (same semitone), so this plays exactly once.
            if (onNotePreview)
                onNotePreview(noteEditClipIndex, moveHit, newPitch, true /*gestureStart*/);
            if (onNoteEdited)
                onNoteEdited(noteEditClipIndex, moveHit, newPitch, true /*isDragging*/);
            noteDragIndex = moveHit;
            noteSelectedIndex = moveHit;
            noteDragGrabY = e.y;
            noteDragGrabPitch = newPitch;
            noteDragEngaged = true;  // intent is already an edit — no dead zone for this press
            setMouseCursor(juce::MouseCursor::UpDownResizeCursor);
            repaint();
            return;
        }
        if (isXInNoteEditClip(e.x)) {
            noteSelectedIndex = -1;
            repaint();
            return;
        }
        // Off the editing clip -> finish (MainComponent clears edit mode) and CONSUME the
        // click (first press only closes the editor; a second click selects/moves anything).
        if (onNoteEdited)
            onNoteEdited(noteEditClipIndex, -1, -1, false /*finish sentinel*/);
        noteEditClipIndex = -1;
        noteDragIndex = -1;
        noteHoveredIndex = -1;
        noteSelectedIndex = -1;
        repaint();
        return;
    }

    // FIRST: Check for edge clicks (even if slightly outside clip bounds)
    // This must happen before checking if we're inside a clip. Uses the nearest-edge helper so a
    // shared boundary between two adjacent cut clips is split by cursor side — the side the user
    // presses decides which clip/edge is grabbed (both sides are reachable).
    int edgeClipIndex = -1;
    int edgeType = -1;
    findResizeEdge(e.x, edgeClipIndex, edgeType);

    // If we found an edge, start resize mode immediately
    if (edgeClipIndex >= 0 && edgeClipIndex < static_cast<int>(clips->size())) {
        const auto& clip = (*clips)[edgeClipIndex];
        
        // Start resize mode immediately (no hold time needed for resize)
        resizingClipIndex = edgeClipIndex;
        resizeEdge = (edgeType == 1); // false = left edge, true = right edge
        resizeStartX = e.x;
        originalResizeStartPosition = clip.startPosition;
        // Use current length as baseline - onClipResize will handle extension limits
        originalResizeLength = static_cast<int>(clip.data.size());
        originalResizeData = clip.data; // Save original data for undo
        // Initialize smoothing state for resize
        smoothedResizePosition = static_cast<int>(e.x / PIXELS_PER_SAMPLE);
        lastResizePosition = smoothedResizePosition;

        // Note: Collapse detection removed - onClipResize handles all boundary logic consistently
        // This prevents mismatches between mouseDrag boundary enforcement and onClipResize data selection

        // CRITICAL: Clear any pending drag state to prevent interference
        // Resize takes priority over drag - they should never happen simultaneously
        pendingDragClipIndex = -1;
        dragReady = false;
        draggingClipIndex = -1;
        
        setMouseCursor(juce::MouseCursor::LeftRightResizeCursor);
        repaint();
        return;
    }
    
    // SECOND: Check if clicking inside a clip (for dragging)
    int clickedClip = getClipIndexAtPosition(e.x);

    // Safety check: ensure clickedClip is valid
    if (clickedClip >= 0 && clickedClip < static_cast<int>(clips->size())) {
        const auto& clip = (*clips)[clickedClip];

        // Safety check: ensure clip has valid data
        if (clip.data.empty()) {
            // Empty clip - just return, playhead update is handled by PlayheadOverlay
            return;
        }

        // Safety check: ensure clip startPosition is valid
        if (clip.startPosition < 0) {
            return;
        }

        // Notify parent of clip selection
        if (onSelectClip) {
            onSelectClip(clickedClip);
        }

        // Not on edge - arm a normal body drag.
        // The playhead update is already handled by PlayheadOverlay before events reach here,
        // and a plain click still behaves like selection until the drag threshold is crossed.
        pendingDragClipIndex = clickedClip;
        mouseDownTime = std::chrono::steady_clock::now();
        dragReady = false;
        
        // CRITICAL: Clear any active resize state to prevent interference
        // Drag takes priority over resize when clicking inside clip (not on edge)
        // They should never happen simultaneously
        resizingClipIndex = -1;
        resizeEdge = false;
        resizeStartX = 0;
        originalResizeStartPosition = 0;
        originalResizeLength = 0;
        originalResizeData.clear();
        smoothedResizePosition = 0;
        lastResizePosition = 0;

        // Store initial drag state for when drag actually starts
        dragStartX = e.x;
        dragStartPosition = clip.startPosition;
        
        // Safety check: ensure calculation doesn't cause issues
        float clipStartX = clip.startPosition * PIXELS_PER_SAMPLE;
        if (e.x >= 0 && clipStartX >= 0) {
            dragOffsetX = e.x - static_cast<int>(clipStartX);
        } else {
            dragOffsetX = 0;
        }
        dragPosition = clip.startPosition;
        smoothedDragPosition = clip.startPosition;
        smoothedDragInitialized = false; // Reset so first drag frame initializes to mouse position

        // Don't forward to parent - this would create a circular loop
        // The playhead update is already handled by PlayheadOverlay before events reach here
        // Just set up the pending drag state and let the playhead update happen naturally
        
        repaint();
        return;
    }
    
    // Reset any pending drag or resize
    pendingDragClipIndex = -1;
    dragReady = false;
    resizingClipIndex = -1;

    // Clear clip selection when clicking on empty space
    // Clicking on empty space deselects any clip but selects this track
    if (onSelectClip) {
        onSelectClip(-1);  // -1 indicates no clip selected, but track is selected via callback
    }
}
