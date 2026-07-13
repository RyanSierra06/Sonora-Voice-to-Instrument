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

void MainComponent::PlayheadOverlay::mouseDrag(const juce::MouseEvent& e) {
    try {
        const int TIMELINE_HEIGHT = 28;

        // MODAL "edit volume": forward drags to the edited clip's waveform so a grabbed dot
        // actually moves; never scrub the playhead while editing.
        if (owner.isEnvelopeEditing()) {
            if (auto* wf = owner.envelopeEditWaveform())
                if (wf->isShowing()) wf->mouseDrag(e.getEventRelativeTo(wf));
            return;
        }

        // MODAL "edit notes": forward drags to the edited clip's waveform so a grabbed
        // note changes pitch; never scrub the playhead while editing.
        if (owner.isNoteEditing()) {
            if (auto* wf = owner.noteEditWaveform())
                if (wf->isShowing()) wf->mouseDrag(e.getEventRelativeTo(wf));
            return;
        }

        // MODAL "edit fades": forward drags to the edited clip's waveform so a grabbed
        // corner handle moves; never scrub the playhead while editing.
        if (owner.isFadeEditing()) {
            if (auto* wf = owner.fadeEditWaveform())
                if (wf->isShowing()) wf->mouseDrag(e.getEventRelativeTo(wf));
            return;
        }

        // MARQUEE: update the rubber-band rect, recompute the live selection, auto-scroll.
        if (owner.marqueeActive) {
            int sx = owner.trackViewport.getViewPositionX();
            int sy = owner.trackViewport.getViewPositionY();
            owner.marqueeCurrent = { e.x + sx - 4, e.y - TIMELINE_HEIGHT + sy };
            owner.updateMarqueeSelection();
            owner.autoScrollForDrag();   // scroll left/right toward the far ends while dragging
            repaint();
            return;
        }

        // ⌘ held during a drag = marquee, even if the press started WITHOUT ⌘ (click → ⌘ →
        // drag). ⌘ never moves a clip, so this wins over a clip/group/playhead drag. A
        // deliberate resize gesture is left alone.
        if (e.mods.isCommandDown() && !e.mods.isRightButtonDown()) {
            bool resizing = false;
            for (auto& lane : owner.trackLanes) {
                if (!lane) continue;
                if (auto* w = lane->getWaveformComponent())
                    if (w->isResizingClip()) { resizing = true; break; }
            }
            if (!resizing) {
                // Cancel any tentative clip-drag / group-arm / playhead-drag + previews.
                for (auto& lane : owner.trackLanes) {
                    if (!lane) continue;
                    if (auto* w = lane->getWaveformComponent()) w->cancelInteractions();
                    lane->clearDragPreview();
                }
                owner.isDraggingClip = false;
                owner.draggingClipIndex = -1;
                owner.groupDragActive = false;
                groupArmed = false;
                dragging = false;

                // Begin the marquee anchored at the ORIGINAL press point so the box spans
                // from where the user first clicked to the current cursor.
                int sx = owner.trackViewport.getViewPositionX();
                int sy = owner.trackViewport.getViewPositionY();
                int downY = std::max(e.getMouseDownY(), TIMELINE_HEIGHT + 1);
                owner.marqueeActive  = true;
                owner.marqueeStart   = { e.getMouseDownX() + sx - 4, downY - TIMELINE_HEIGHT + sy };
                owner.marqueeCurrent = { e.x + sx - 4, e.y - TIMELINE_HEIGHT + sy };
                owner.updateMarqueeSelection();
                owner.autoScrollForDrag();
                repaint();
                for (auto& lane : owner.trackLanes) if (lane) lane->repaint();
                return;
            }
        }

        // GROUP DRAG: move the whole multi-selection together once past the threshold.
        if (groupArmed) {
            int sx = owner.trackViewport.getViewPositionX();
            int sy = owner.trackViewport.getViewPositionY();
            int curContentX = e.x + sx - 4;
            int curContentY = e.y - TIMELINE_HEIGHT + sy;
            int dxPix = curContentX - groupStartContentX;
            int dyPix = curContentY - groupStartContentY;

            if (!owner.groupDragActive) {
                if (std::abs(dxPix) < 6 && std::abs(dyPix) < 6) return; // still a click, not a move
                owner.groupDragActive = true;                          // lift the originals (ghost takes over)
                owner.smoothedScrollX = static_cast<float>(owner.trackViewport.getViewPositionX());
            }

            const float PIXELS_PER_SAMPLE = 120.0f / 44100.0f;
            const int trackStride = MainComponent::TRACK_HEIGHT + 1;
            int rawTimeDelta = static_cast<int>(std::round(dxPix / PIXELS_PER_SAMPLE));
            int rawTrackDelta = static_cast<int>(std::round(static_cast<float>(dyPix) / trackStride));

            // Clamp at the group level so the selection stays rigid and never falls off an edge.
            int maxTrackIdx = static_cast<int>(owner.tracks.size()) - 1;
            if (rawTimeDelta < -groupMinOrigStart) rawTimeDelta = -groupMinOrigStart;
            if (rawTrackDelta < -groupMinSrcTrack) rawTrackDelta = -groupMinSrcTrack;
            if (rawTrackDelta > maxTrackIdx - groupMaxSrcTrack) rawTrackDelta = maxTrackIdx - groupMaxSrcTrack;
            groupPreviewTimeDelta = rawTimeDelta;
            groupPreviewTrackDelta = rawTrackDelta;

            owner.autoScrollForDrag();
            repaint();
            for (auto& lane : owner.trackLanes) if (lane) lane->repaint();
            return;
        }

        // PRIORITY 1: Check if any waveform is resizing a clip
        // PRIORITY 2: Check if any waveform is dragging a clip OR has a pending drag
        // so WaveformComponent can decide when the body drag threshold has been crossed.
        bool anyClipResizing = false;
        bool anyClipDragging = false;
        bool anyPendingDrag = false;
        size_t resizingTrackIndex = 0;
        size_t draggingTrackIndex = 0;

        for (size_t i = 0; i < owner.trackLanes.size(); i++) {
            if (i >= owner.trackLanes.size() || !owner.trackLanes[i]) {
                continue;
            }

            if (auto* waveform = owner.trackLanes[i]->getWaveformComponent()) {
                // Check for resizing (highest priority)
                if (waveform->isResizingClip()) {
                    anyClipResizing = true;
                    resizingTrackIndex = i;
                    break; // Resize takes priority, stop searching
                }

                if (waveform->isDraggingClip()) {
                    anyClipDragging = true;
                    draggingTrackIndex = i;
                    break;
                }
                // Also check if there's a pending drag waiting for the drag threshold.
                if (waveform->hasPendingDrag()) {
                    anyPendingDrag = true;
                    draggingTrackIndex = i;
                    // Don't break - check for active drags first, but remember pending drag track
                }
            }
        }

        // PRIORITY 1: If we found a resize, forward drag events to that track
        if (anyClipResizing) {
            // A clip is being resized - forward drag events to the track lane
            if (resizingTrackIndex < owner.trackLanes.size() && owner.trackLanes[resizingTrackIndex]) {
                try {
                    auto* lane = owner.trackLanes[resizingTrackIndex].get();
                    if (lane && lane->getParentComponent() != nullptr && lane->isShowing()) {
                        juce::MouseEvent laneEvent = e.getEventRelativeTo(lane);
                        lane->mouseDrag(laneEvent);
                    }
                } catch (...) {
                    // If forwarding fails, just continue
                }
            }
            
            repaint();
            owner.repaint();
            return; // Don't handle playhead dragging when resizing
        }
        
        // PRIORITY 2: Handle drag or a body click that is still deciding whether it becomes a drag.
        if (anyClipDragging || anyPendingDrag) {
            // A clip is being dragged or waiting for the drag threshold.
            // Forward drag events to the track lane and update playhead
            const float PIXELS_PER_SAMPLE = 120.0f / 44100.0f;
            int scrollX = owner.trackViewport.getViewPositionX();
            if (scrollX < 0) scrollX = 0;

            float clickPosInContent = std::max(0.0f, static_cast<float>(e.x + scrollX - 4));
            owner.playheadPosition = std::max(0, static_cast<int>(clickPosInContent / PIXELS_PER_SAMPLE));

            // Forward drag event to track lane so WaveformComponent can check threshold and start drag.
            size_t targetTrackIndex = draggingTrackIndex;
            if (targetTrackIndex < owner.trackLanes.size() && owner.trackLanes[targetTrackIndex]) {
                try {
                    auto* lane = owner.trackLanes[targetTrackIndex].get();
                    if (lane && lane->getParentComponent() != nullptr && lane->isShowing()) {
                        juce::MouseEvent laneEvent = e.getEventRelativeTo(lane);
                        lane->mouseDrag(laneEvent);
                    }
                } catch (...) {
                    // If forwarding fails, just continue
                }
            }
            
            repaint();
            owner.repaint();
        } else if (dragging && !owner.recording) {
            // Only handle playhead dragging if we started dragging the playhead (and no clip is being dragged)
            const float PIXELS_PER_SAMPLE = 120.0f / 44100.0f;
            const int SAMPLE_RATE = 44100;
            const int SMALL_INCREMENT = SAMPLE_RATE / 10; // 0.1 seconds - same as arrow keys
            int scrollX = owner.trackViewport.getViewPositionX();
            if (scrollX < 0) scrollX = 0;

            // AUTO-SCROLL when playhead is dragged near viewport edges (same as clip dragging)
            juce::Point<int> globalMousePos = juce::Desktop::getInstance().getMousePosition();
            juce::Point<int> viewportMousePos = owner.trackViewport.getLocalPoint(nullptr, globalMousePos);
            int mouseXInViewport = viewportMousePos.x;
            int viewportWidth = owner.trackViewport.getWidth();

            int scrollTriggerMargin = 350;
            int leftTriggerMargin = scrollTriggerMargin + 100;
            int minScrollSpeed = 10;
            int maxScrollSpeed = 110;

            int currentScrollX = owner.trackViewport.getViewPositionX();
            int targetScrollX = currentScrollX;
            bool needsScroll = false;

            // Check if mouse is near RIGHT edge - scroll right
            if (mouseXInViewport > viewportWidth - scrollTriggerMargin) {
                needsScroll = true;
                float edgeProximity = static_cast<float>(mouseXInViewport - (viewportWidth - scrollTriggerMargin)) / scrollTriggerMargin;
                edgeProximity = std::min(1.0f, std::max(0.0f, edgeProximity));
                int scrollAmount = minScrollSpeed + static_cast<int>((maxScrollSpeed - minScrollSpeed) * edgeProximity);
                targetScrollX = currentScrollX + scrollAmount;

                // Expand container if needed
                owner.updateTrackContainerSize();
            }
            // Check if mouse is near LEFT edge - scroll left
            else if (mouseXInViewport < leftTriggerMargin) {
                needsScroll = true;
                float edgeProximity;
                if (mouseXInViewport <= 0) {
                    edgeProximity = 1.0f;
                } else {
                    edgeProximity = static_cast<float>(leftTriggerMargin - mouseXInViewport) / leftTriggerMargin;
                    edgeProximity = std::min(1.0f, std::max(0.0f, edgeProximity));
                }
                int scrollAmount = minScrollSpeed + static_cast<int>((maxScrollSpeed - minScrollSpeed) * edgeProximity);
                targetScrollX = currentScrollX - scrollAmount;
                targetScrollX = std::max(0, targetScrollX);
            }

            // Apply scroll with smoothing
            if (needsScroll) {
                const float SCROLL_SMOOTHING = 0.12f;
                float smoothedScrollX = static_cast<float>(currentScrollX);
                float scrollDelta = static_cast<float>(targetScrollX) - smoothedScrollX;
                smoothedScrollX += scrollDelta * SCROLL_SMOOTHING;

                int containerWidth = owner.trackContainer.getWidth();
                int maxScrollX = std::max(0, containerWidth - viewportWidth);
                int finalScrollX = static_cast<int>(std::round(smoothedScrollX));
                finalScrollX = std::max(0, std::min(maxScrollX, finalScrollX));

                owner.trackViewport.setViewPosition(finalScrollX, owner.trackViewport.getViewPositionY());
                scrollX = finalScrollX; // Update for position calculation below
            }

            float clickPosInContent = static_cast<float>(e.x + scrollX - 4);

            // Calculate bounds using the same logic as arrow keys
            // Left boundary: 0 (in sample space)
            // Right boundary: Use the same maxContentPosition calculation as arrow keys
            int containerWidth = owner.trackContainer.getWidth();
            int waveformWidth = containerWidth - TRACK_CONTROLS_WIDTH - 48; // 48px for padding/margins
            const int BUFFER_SECONDS = 2;
            const int BUFFER_SAMPLES = SAMPLE_RATE * BUFFER_SECONDS; // 2 seconds worth of samples
            int maxContentPosition = static_cast<int>((waveformWidth - 4) / PIXELS_PER_SAMPLE) + BUFFER_SAMPLES;

            // Subtract THREE increments to match arrow key behavior
            // This ensures the playhead stops at the same position as arrow keys
            int effectiveMaxPosition = maxContentPosition;
            if (maxContentPosition > 0) {
                effectiveMaxPosition = maxContentPosition - (SMALL_INCREMENT * 3);
                if (effectiveMaxPosition < 0) effectiveMaxPosition = 0;
            }

            // Convert to sample position
            int newSamplePosition = static_cast<int>(clickPosInContent / PIXELS_PER_SAMPLE);

            // Clamp to bounds: minimum 0, maximum effectiveMaxPosition
            newSamplePosition = std::max(0, newSamplePosition);
            if (maxContentPosition > 0) {
                newSamplePosition = std::min(effectiveMaxPosition, newSamplePosition);
            }

            owner.playheadPosition = newSamplePosition;

            // If playing, seek to the new position
            if (owner.playing) {
                try {
                    owner.player.setPosition(static_cast<unsigned long>(owner.playheadPosition));
                } catch (...) {
                    // If seek fails, just continue
                }
            }

            repaint();
            owner.repaint();
        } else {
            // Not dragging playhead or clip - let drag events pass through naturally
            // The underlying components will handle drag events themselves
        }
    } catch (...) {
        // If anything fails, just do nothing
    }
}

void MainComponent::PlayheadOverlay::mouseUp(const juce::MouseEvent& e) {
    try {
        // MODAL "edit volume": forward the release to the edited clip's waveform so the
        // dot drag is finalized (and the player re-renders).
        if (owner.isEnvelopeEditing()) {
            if (auto* wf = owner.envelopeEditWaveform())
                if (wf->isShowing()) wf->mouseUp(e.getEventRelativeTo(wf));
            return;
        }

        // MODAL "edit notes": forward the release to the edited clip's waveform so the
        // pitch drag is finalized (and the clip re-renders).
        if (owner.isNoteEditing()) {
            if (auto* wf = owner.noteEditWaveform())
                if (wf->isShowing()) wf->mouseUp(e.getEventRelativeTo(wf));
            return;
        }

        // MODAL "edit fades": forward the release to the edited clip's waveform so the
        // fade-handle drag is finalized (and the player re-renders).
        if (owner.isFadeEditing()) {
            if (auto* wf = owner.fadeEditWaveform())
                if (wf->isShowing()) wf->mouseUp(e.getEventRelativeTo(wf));
            return;
        }

        // MARQUEE: finish the rubber-band; the selection is already set.
        if (owner.marqueeActive) {
            owner.marqueeActive = false;
            repaint();
            return;
        }

        // GROUP DRAG: commit the rigid group move, or collapse to nothing if it was a click.
        if (groupArmed) {
            groupArmed = false;
            bool wasMoving = owner.groupDragActive;
            if (wasMoving) {
                owner.groupDragActive = false;   // unhide originals before any (possibly no-op) move
                owner.smoothedScrollX = 0.0f;
                owner.onMoveClipGroup(groupPreviewTimeDelta, groupPreviewTrackDelta);
            }
            // A plain click (no move) on a selected clip keeps the group selection as-is.
            // Always repaint the lanes so hidden originals reappear even if the move was a no-op.
            if (wasMoving)
                for (auto& lane : owner.trackLanes) if (lane) lane->repaint();
            repaint();
            return;
        }

        // PRIORITY 1: Check if any waveform is resizing a clip
        // PRIORITY 2: Check if any waveform is dragging a clip OR has a pending drag
        bool anyClipResizing = false;
        bool anyClipDragging = false;
        bool anyPendingDrag = false;
        size_t resizingTrackIndex = 0;
        size_t draggingTrackIndex = 0;

        for (size_t i = 0; i < owner.trackLanes.size(); i++) {
            if (i >= owner.trackLanes.size() || !owner.trackLanes[i]) {
                continue;
            }

            if (auto* waveform = owner.trackLanes[i]->getWaveformComponent()) {
                // Check for resizing (highest priority)
                if (waveform->isResizingClip()) {
                    anyClipResizing = true;
                    resizingTrackIndex = i;
                    break; // Resize takes priority, stop searching
                }

                if (waveform->isDraggingClip()) {
                    anyClipDragging = true;
                    draggingTrackIndex = i;
                    break;
                }
                // Also check for pending drag
                if (waveform->hasPendingDrag()) {
                    anyPendingDrag = true;
                    draggingTrackIndex = i;
                    // Don't break - check for active drags first
                }
            }
        }

        // PRIORITY 1: Forward mouseUp for resizing clips
        if (anyClipResizing) {
            if (resizingTrackIndex < owner.trackLanes.size() && owner.trackLanes[resizingTrackIndex]) {
                try {
                    auto* lane = owner.trackLanes[resizingTrackIndex].get();
                    if (lane && lane->getParentComponent() != nullptr && lane->isShowing()) {
                        juce::MouseEvent laneEvent = e.getEventRelativeTo(lane);
                        lane->mouseUp(laneEvent);
                    }
                } catch (...) {
                    // If forwarding fails, just continue
                }
            }
        }
        // PRIORITY 2: Forward mouseUp for dragging clips (only if not resizing)
        else if (anyClipDragging || anyPendingDrag) {
            // A clip is being dragged or was pending - forward mouse up to the track lane
            if (draggingTrackIndex < owner.trackLanes.size() && owner.trackLanes[draggingTrackIndex]) {
                try {
                    auto* lane = owner.trackLanes[draggingTrackIndex].get();
                    if (lane && lane->getParentComponent() != nullptr && lane->isShowing()) {
                        juce::MouseEvent laneEvent = e.getEventRelativeTo(lane);
                        lane->mouseUp(laneEvent);
                    }
                } catch (...) {
                    // If forwarding fails, just continue
                }
            }
        }
        
        if (dragging) {
            dragging = false;
        }
    } catch (...) {
        // If anything fails, just reset dragging state
        dragging = false;
    }
}
