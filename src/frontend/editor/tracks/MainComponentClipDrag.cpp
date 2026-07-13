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

void MainComponent::onClipDrag(size_t trackIndex, int clipIndex, int newPosition, bool isDragging) {
    
    // Safety checks
    if (trackIndex >= tracks.size()) return;
    if (clipIndex < 0 || clipIndex >= static_cast<int>(tracks[trackIndex].clips.size())) return;
    if (newPosition < 0) newPosition = 0; // Clamp position
    
    if (isDragging) {
        // Start or update drag
        if (!this->isDraggingClip) {
            // Safety check: ensure clip exists before copying
            if (clipIndex >= 0 && clipIndex < static_cast<int>(tracks[trackIndex].clips.size())) {
                // Save undo state BEFORE any position changes (only once per drag)
                saveUndoState("Move clip");
                this->undoStateSavedForDrag = true;
                
                // Initialize drag state
                this->isDraggingClip = true;
                this->draggingSourceTrackIndex = trackIndex;
                this->draggingClipIndex = clipIndex;
                this->draggingTargetTrackIndex = trackIndex; // Start in same track
                this->draggingClipCopy = tracks[trackIndex].clips[clipIndex];
                
                // Get the drag offset from the waveform component (where user clicked within clip)
                if (trackIndex < trackLanes.size() && trackLanes[trackIndex]) {
                    if (auto* waveform = trackLanes[trackIndex]->getWaveformComponent()) {
                        // Get the drag offset directly from the waveform component
                        // This preserves where the user clicked within the clip
                        this->draggingClipOffsetX = waveform->getDragOffsetX();
                    }
                }
                
                // Initialize smooth scroll state when drag starts
                smoothedScrollX = static_cast<float>(trackViewport.getViewPositionX());
                
                // CRITICAL: Initialize maximum container width tracker with current width
                // This ensures we preserve the extended width when dragging left after extending right
                maxContainerWidthReached = trackContainer.getWidth();
            } else {
                return; // Invalid clip index
            }
        }
        
        // CRITICAL: iMovie-style scroll - use MOUSE CURSOR position, not clip edges
        // This ensures consistent scroll behavior regardless of clip length
        const float PIXELS_PER_SAMPLE = 120.0f / 44100.0f;
        int clipStartPixelX = static_cast<int>(newPosition * PIXELS_PER_SAMPLE);
        int clipEndPosition = newPosition + static_cast<int>(draggingClipCopy.data.size());
        int clipEndPixelX = static_cast<int>(clipEndPosition * PIXELS_PER_SAMPLE);

        // Get current viewport and container info
        int viewportWidth = trackViewport.getWidth();
        int currentScrollX = trackViewport.getViewPositionX();

        // Get MOUSE CURSOR position relative to viewport for scroll triggering
        juce::Point<int> globalMousePos = juce::Desktop::getInstance().getMousePosition();
        juce::Point<int> viewportMousePos = trackViewport.getLocalPoint(nullptr, globalMousePos);
        int mouseXInViewport = viewportMousePos.x;

        // Initialize smoothed scroll position if needed
        if (smoothedScrollX == 0.0f) {
            smoothedScrollX = static_cast<float>(currentScrollX);
        }

        bool needsContainerUpdate = false;
        int targetScrollX = currentScrollX;

        // AUTO-SCROLL TRIGGER: Use MOUSE CURSOR position (iMovie-style)
        // Scroll triggers when cursor approaches viewport edges, not clip edges
        int scrollTriggerMargin = 350;  // Start auto-scroll 350px from edge (triggers early)
        int minScrollSpeed = 10;        // Gentle scroll speed at outer edge of trigger zone
        int maxScrollSpeed = 110;       // Capped max speed

        // Check if clip would extend beyond container (need to grow container)
        if (clipStartPixelX < 0 || clipEndPixelX > trackContainer.getWidth()) {
            needsContainerUpdate = true;
        }

        // Check if MOUSE CURSOR is near the RIGHT edge of viewport - scroll right
        if (mouseXInViewport > viewportWidth - scrollTriggerMargin) {
            needsContainerUpdate = true;
            // Linear ramp from minSpeed to maxSpeed (capped, not exponential)
            float edgeProximity = static_cast<float>(mouseXInViewport - (viewportWidth - scrollTriggerMargin)) / scrollTriggerMargin;
            edgeProximity = std::min(1.0f, std::max(0.0f, edgeProximity));
            int scrollAmount = minScrollSpeed + static_cast<int>((maxScrollSpeed - minScrollSpeed) * edgeProximity);
            targetScrollX = currentScrollX + scrollAmount;
        }
        // Check if MOUSE CURSOR is near the LEFT edge of viewport - scroll left
        // Use larger trigger zone on left to match the feel of right side
        // Also handle when mouse is over track controls (negative X values)
        int leftTriggerMargin = scrollTriggerMargin + 100; // Trigger earlier on left
        if (mouseXInViewport < leftTriggerMargin) {
            needsContainerUpdate = true;
            // Linear ramp from minSpeed to maxSpeed
            // If mouse is negative (over track controls), use max speed
            float edgeProximity;
            if (mouseXInViewport <= 0) {
                edgeProximity = 1.0f; // Max speed when over track controls
            } else {
                edgeProximity = static_cast<float>(leftTriggerMargin - mouseXInViewport) / leftTriggerMargin;
                edgeProximity = std::min(1.0f, std::max(0.0f, edgeProximity));
            }
            int scrollAmount = minScrollSpeed + static_cast<int>((maxScrollSpeed - minScrollSpeed) * edgeProximity);
            targetScrollX = currentScrollX - scrollAmount;
            targetScrollX = std::max(0, targetScrollX);
        }
        
        // Throttle container updates to prevent lag (update every few frames, not every frame)
        static int frameCounter = 0;
        frameCounter++;
        bool shouldUpdateContainer = needsContainerUpdate && (frameCounter % 3 == 0); // Update every 3rd frame
        
        if (shouldUpdateContainer) {
            // Update container size to accommodate the clip (throttled for performance)
            updateTrackContainerSize();
            
            // Get max scroll position after container update
            int containerWidth = trackContainer.getWidth();
            int maxScrollX = std::max(0, containerWidth - viewportWidth);
            targetScrollX = std::min(targetScrollX, maxScrollX);
        }
        
        // Apply smooth scrolling using exponential smoothing
        // This creates buttery-smooth, consistent scroll feel
        if (needsContainerUpdate) {
            // Lower smoothing = smoother easing (more gradual acceleration/deceleration)
            const float SCROLL_SMOOTHING = 0.12f; // 12% per frame - very smooth

            float scrollDelta = static_cast<float>(targetScrollX) - smoothedScrollX;
            smoothedScrollX += scrollDelta * SCROLL_SMOOTHING;
            
            // Clamp to valid range
            int containerWidth = trackContainer.getWidth();
            int maxScrollX = std::max(0, containerWidth - viewportWidth);
            smoothedScrollX = std::max(0.0f, std::min(static_cast<float>(maxScrollX), smoothedScrollX));
            
            // Apply smoothed scroll position
            int smoothedScrollInt = static_cast<int>(std::round(smoothedScrollX));
            trackViewport.setViewPosition(smoothedScrollInt, trackViewport.getViewPositionY());
        } else {
            // Not extending view - reset smoothed scroll to current position
            smoothedScrollX = static_cast<float>(currentScrollX);
        }
        
        // Update drag position - always update, even if same track
        this->draggingNewPosition = newPosition;
        // NOTE: Don't update draggingTargetTrackIndex here - trackIndex is the SOURCE track
        // The target track is determined by mouse position in the timer callback
        
        // For same-track dragging: Update the actual clip position temporarily during drag
        // This makes the actual clip move with the cursor, not just a preview
        // For cross-track dragging: Keep original position, actual clip is shown on target track
        if (this->draggingTargetTrackIndex == trackIndex && 
            trackIndex < tracks.size() && 
            clipIndex >= 0 && clipIndex < static_cast<int>(tracks[trackIndex].clips.size())) {
            // Same-track dragging: update clip position directly so it follows cursor
            tracks[trackIndex].clips[clipIndex].startPosition = newPosition;
            isCrossTrackDrag = false; // Same track, not cross-track
        } else {
            // Cross-track dragging: restore original position to hide it on source track
            if (trackIndex < tracks.size() && 
                clipIndex >= 0 && clipIndex < static_cast<int>(tracks[trackIndex].clips.size())) {
                tracks[trackIndex].clips[clipIndex].startPosition = draggingClipCopy.startPosition;
                isCrossTrackDrag = true; // Cross-track drag
            }
        }
        // For cross-track dragging, the actual clip is shown on target track in timer callback
        
        // Repaint to show the clip at its new position (with safety checks)
        repaint();
        for (size_t i = 0; i < trackLanes.size(); i++) {
            if (i < trackLanes.size() && trackLanes[i]) {
                trackLanes[i]->repaint();
            }
        }
    } else {
        // Drag ended - determine final target track from current mouse position and perform move
        if (this->isDraggingClip) {
            // Store values locally before any operations that might modify state
            size_t sourceTrack = draggingSourceTrackIndex;
            size_t targetTrack = draggingTargetTrackIndex; // Start with last known target
            int clipIdx = draggingClipIndex;
            int finalPosition = newPosition;
            
            // Update the final drag position from the callback
            this->draggingNewPosition = newPosition;
            
            // Determine final target track from current mouse position (in case it changed at the last moment)
            try {
                juce::Point<int> globalMousePos = juce::Desktop::getInstance().getMousePosition();
                juce::Point<int> localMousePos = trackViewport.getLocalPoint(nullptr, globalMousePos);
                juce::Point<int> containerMousePos = trackContainer.getLocalPoint(&trackViewport, localMousePos);
                
                // Find which track the mouse is currently over
                for (size_t j = 0; j < trackLanes.size(); j++) {
                    if (j < trackLanes.size() && trackLanes[j] && 
                        trackLanes[j]->getBounds().contains(containerMousePos)) {
                        targetTrack = j; // Update to final target track
                        
                        // Recalculate position in final target track
                        // Use waveform component local coordinates to match dragOffsetX coordinate system
                        const float PIXELS_PER_SAMPLE = 120.0f / 44100.0f;
                        if (auto* targetWaveform = trackLanes[j]->getWaveformComponent()) {
                            // Convert mouse position to waveform component local coordinates
                            juce::Point<int> waveformLocalPos = targetWaveform->getLocalPoint(&trackContainer, containerMousePos);
                            
                            // Calculate position in waveform component space (same coordinate system as dragOffsetX)
                            int waveformX = waveformLocalPos.x;
                            int newPositionInWaveformSpace = waveformX - draggingClipOffsetX;
                            finalPosition = std::max(0, static_cast<int>(newPositionInWaveformSpace / PIXELS_PER_SAMPLE));
                        } else {
                            // Fallback: use lane position
                            juce::Point<int> lanePos = trackLanes[j]->getLocalPoint(&trackContainer, containerMousePos);
                            int scrollX = trackViewport.getViewPositionX();
                            if (scrollX < 0) scrollX = 0;
                            int absoluteX = lanePos.x + scrollX;
                            int adjustedX = absoluteX - draggingClipOffsetX;
                            finalPosition = std::max(0, static_cast<int>(adjustedX / PIXELS_PER_SAMPLE));
                        }
                        break;
                    }
                }
            } catch (...) {
                // If coordinate conversion fails, use the last known target track
            }
            
            // Update the final target track
            this->draggingTargetTrackIndex = targetTrack;
            this->draggingNewPosition = finalPosition;
            
            // Safety checks before moving clip - use local variables
            // Re-check bounds one more time before accessing clip data
            if (sourceTrack < tracks.size() && 
                targetTrack < tracks.size() &&
                clipIdx >= 0 &&
                clipIdx < static_cast<int>(tracks[sourceTrack].clips.size()) &&
                !tracks[sourceTrack].clips[clipIdx].data.empty()) {
                
                // Get the original position BEFORE any operations - with safety check
                int originalPosition = 0;
                try {
                    originalPosition = tracks[sourceTrack].clips[clipIdx].startPosition;
                } catch (...) {
                    // If access fails, just use 0 and proceed with move
                    originalPosition = 0;
                }
                
                // Clear all drag previews (with safety checks)
                isCrossTrackDrag = false; // Reset flag
                for (size_t i = 0; i < trackLanes.size(); i++) {
                    if (i < trackLanes.size() && trackLanes[i]) {
                        trackLanes[i]->clearDragPreview();
                    }
                }
                
                // For same-track dragging, the clip position was already updated during drag
                // We just need to finalize it (sort clips, repaint, etc.)
                // For cross-track dragging, we need to actually move the clip
                if (sourceTrack != targetTrack) {
                    // Cross-track move: actually move the clip
                    // Reset drag state FIRST to prevent double-move
                    this->isDraggingClip = false;
                    maxContainerWidthReached = 0; // Reset maximum width tracker
                    
                    // Restore original position before moving (in case it was updated during same-track drag)
                    if (sourceTrack < tracks.size() && 
                        clipIdx >= 0 && clipIdx < static_cast<int>(tracks[sourceTrack].clips.size())) {
                        // Use the saved copy's original position
                        tracks[sourceTrack].clips[clipIdx].startPosition = draggingClipCopy.startPosition;
                    }
                    
                    try {
                        onMoveClip(sourceTrack, clipIdx, targetTrack, finalPosition);
                    } catch (...) {
                        // If move fails, state is already reset - just continue
                    }
                } else {
                    // Same-track: position was already updated during drag, but we need to handle collisions
                    // Get the clip that was moved
                    if (sourceTrack < tracks.size() && 
                        clipIdx >= 0 && clipIdx < static_cast<int>(tracks[sourceTrack].clips.size())) {
                        AudioClip movedClip = tracks[sourceTrack].clips[clipIdx];
                        
                        // Temporarily remove it to check collisions with other clips
                        tracks[sourceTrack].clips.erase(tracks[sourceTrack].clips.begin() + clipIdx);
                        
                        // Handle collisions with remaining clips
                        handleClipCollisions(sourceTrack, movedClip);
                        
                        // Add it back at the new position
                        tracks[sourceTrack].clips.push_back(movedClip);
                    }
                    
                    // Sort clips to maintain order
                    if (sourceTrack < tracks.size()) {
                        std::sort(tracks[sourceTrack].clips.begin(), 
                                  tracks[sourceTrack].clips.end(),
                                  [](const AudioClip& a, const AudioClip& b) {
                                      return a.startPosition < b.startPosition;
                                  });
                        
                        // Rebuild player
                        if (playing || recording) {
                            refreshPlayerTracksAfterEdit({sourceTrack});
                        } else {
                            player.clearTracks();
                            for (const auto& track : tracks) {
                                auto rendered = track.renderToBuffer();
                                if (!rendered.empty()) {
                                    player.addTrack(rendered);
                                }
                            }
                        }

                        // Update waveforms
                        for (size_t k = 0; k < trackLanes.size(); k++) {
                            if (k < trackLanes.size() && trackLanes[k]) {
                                if (auto* waveform = trackLanes[k]->getWaveformComponent()) {
                                    waveform->repaint();
                                }
                                trackLanes[k]->repaint();
                            }
                        }
                    }
                    
                    // Reset drag state
                    this->isDraggingClip = false;
                    smoothedScrollX = 0.0f; // Reset smooth scroll state
                    maxContainerWidthReached = 0; // Reset maximum width tracker
                }
            } else {
                // Invalid state, just reset
                this->isDraggingClip = false;
                smoothedScrollX = 0.0f; // Reset smooth scroll state
                maxContainerWidthReached = 0; // Reset maximum width tracker
            }
            
            // Reset drag state (if not already reset)
            if (this->isDraggingClip) {
                this->isDraggingClip = false;
                smoothedScrollX = 0.0f; // Reset smooth scroll state
                maxContainerWidthReached = 0; // Reset maximum width tracker
            }
            this->draggingSourceTrackIndex = 0;
            this->draggingClipIndex = -1;
            this->draggingTargetTrackIndex = 0;
            this->draggingNewPosition = 0;
            this->undoStateSavedForDrag = false; // Reset undo state flag
            
            // Clear all drag previews one more time to ensure they're gone
            isCrossTrackDrag = false; // Reset flag
            for (size_t i = 0; i < trackLanes.size(); i++) {
                if (i < trackLanes.size() && trackLanes[i]) {
                    trackLanes[i]->clearDragPreview();
                    // Reset waveform drag state
                    if (auto* waveform = trackLanes[i]->getWaveformComponent()) {
                        waveform->repaint();
                    }
                }
            }
            
            // Force repaint to ensure all previews are cleared
            repaint();
            for (size_t i = 0; i < trackLanes.size(); i++) {
                if (i < trackLanes.size() && trackLanes[i]) {
                    trackLanes[i]->repaint();
                }
            }
        }
    }
}

void MainComponent::onMoveClip(size_t sourceTrackIndex, int clipIndex, size_t targetTrackIndex, int newPosition) {
    
    // Comprehensive safety checks - do ALL checks before any modifications
    if (sourceTrackIndex >= tracks.size() || targetTrackIndex >= tracks.size()) return;
    if (clipIndex < 0) return;
    if (newPosition < 0) newPosition = 0; // Clamp position
    
    // Critical: Check if clip still exists at this index (might have been moved already)
    if (clipIndex >= static_cast<int>(tracks[sourceTrackIndex].clips.size())) {
        return; // Clip doesn't exist at this index (might have been moved already)
    }
    
    // Safety check: ensure clip exists and has data
    if (tracks[sourceTrackIndex].clips[clipIndex].data.empty()) {
        return; // Can't move empty clip
    }
    
    // Save undo state BEFORE any modifications (only if not already saved for this drag)
    // For cross-track moves, undo state might already be saved when drag started
    // But we save it here too to ensure it's saved even if drag started differently
    if (!undoStateSavedForDrag) {
        saveUndoState("Move clip");
        undoStateSavedForDrag = true;
    }
    
    // Re-check ALL bounds one final time before accessing (race condition protection)
    if (sourceTrackIndex >= tracks.size() || targetTrackIndex >= tracks.size()) {
        return; // Track structure changed
    }
    if (clipIndex < 0 || clipIndex >= static_cast<int>(tracks[sourceTrackIndex].clips.size())) {
        return; // Clip index invalid
    }
    
    // Get the clip (make a copy before erasing). Default copy preserves clipId,
    // which is what we want - the clip's identity travels with it across tracks.
    AudioClip clip = tracks[sourceTrackIndex].clips[clipIndex];

    // Verify the clip is valid
    if (clip.data.empty()) {
        return; // Clip is empty, can't move
    }

    // Ensure the moved clip has a stable id (defensive - any clip born from an
    // older code path that didn't assign one gets one now).
    if (clip.clipId == 0) clip.clipId = makeClipId();
    const uint64_t movedClipId = clip.clipId;

    // Remove from source track (with bounds check - re-check before erase)
    if (clipIndex >= 0 && clipIndex < static_cast<int>(tracks[sourceTrackIndex].clips.size())) {
        // Verify the clip at this index matches what we expect (by stable id)
        if (tracks[sourceTrackIndex].clips[clipIndex].clipId == movedClipId) {
            tracks[sourceTrackIndex].clips.erase(tracks[sourceTrackIndex].clips.begin() + clipIndex);
        } else {
            // Clip was modified, abort
            return;
        }
    } else {
        return; // Invalid clip index
    }

    // Update clip position
    clip.startPosition = newPosition;

    // The clip is moving to a new track and possibly a new instrument - cancel
    // any pending conversion job for this clip queued under the *source*
    // instrument, since it would arrive after the move and apply stale audio.
    instrumentProcessor->cancelJobsForClip(movedClipId);

    // Handle clip collisions before adding to target track
    // This will remove or split overlapping clips
    handleClipCollisions(targetTrackIndex, clip);

    // Add to target track (with safety check)
    if (targetTrackIndex < tracks.size()) {
        tracks[targetTrackIndex].clips.push_back(clip);

        // Sort clips by start position (to keep them in order)
        std::sort(tracks[targetTrackIndex].clips.begin(),
                  tracks[targetTrackIndex].clips.end(),
                  [](const AudioClip& a, const AudioClip& b) {
                      return a.startPosition < b.startPosition;
                  });

        // Re-locate the moved clip after the sort by stable id (immune to
        // duplicates of size+position, which the old heuristic could collide on).
        size_t movedIndex = tracks[targetTrackIndex].clips.size();
        for (size_t i = 0; i < tracks[targetTrackIndex].clips.size(); i++) {
            if (tracks[targetTrackIndex].clips[i].clipId == movedClipId) {
                movedIndex = i;
                break;
            }
        }

        // Reconcile the moved clip with the target track's instrument. Handles
        // all four source/target combinations explicitly so the clip is never
        // left stuck in a Queued state without a pending job (which would
        // strand the per-track spinner overlay).
        std::string targetInstrument = tracks[targetTrackIndex].instrumentName;
        if (movedIndex < tracks[targetTrackIndex].clips.size()) {
            auto& movedClip = tracks[targetTrackIndex].clips[movedIndex];

            const int moveEffKeyRoot = (movedClip.clipKeyRoot == -2)
                ? projectKeyRoot : movedClip.clipKeyRoot;
            if (targetInstrument == "Voice" && moveEffKeyRoot >= 0) {
                // Voice track + a key = autotune the voice to that key. Route through
                // processClipForInstrument so the key (and per-note edits, re-applied in
                // onJobComplete) survive the move instead of dropping to raw voice.
                // Revert to raw voice first so it plays the voice (not stale instrument
                // audio) during the brief async autotune.
                movedClip.resourceDataKeepingTrim(movedClip.originalData);
                movedClip.instrumentProcessingState = AudioClip::InstrumentProcessingState::None;
                processClipForInstrument(targetTrackIndex, movedIndex);
            } else if (targetInstrument == "Voice" && movedClip.hasNoteOverrides()) {
                // Voice track, no key, but the clip has per-note pitch edits — render the
                // voice to reflect them (autotune per detectedNotes) so the edits are HEARD,
                // not just shown. onJobComplete then re-renders FX on the result.
                movedClip.resourceDataKeepingTrim(movedClip.originalData);
                movedClip.instrumentProcessingState = AudioClip::InstrumentProcessingState::None;
                queueNoteEditRender(targetTrackIndex, static_cast<int>(movedIndex));
            } else if (targetInstrument == "Voice") {
                // Voice track, no key, no edits — play the unprocessed voice audio. Preserve
                // instrumentData / convertedInstrument as a cache so a later
                // move back to that instrument doesn't pay for another Python run.
                // Keep the trim window so a chopped clip can't re-expand on move.
                movedClip.resourceDataKeepingTrim(movedClip.originalData);
                movedClip.instrumentProcessingState = AudioClip::InstrumentProcessingState::None;
            } else if (clipNeedsConversion(targetTrackIndex, movedClip)) {
                // Target is non-Voice and the clip doesn't already hold cached
                // output for it. Reset to the voice input and queue conversion.
                // Keep any existing instrumentData (cache for a *different*
                // instrument) — processClipForInstrument's guard ignores it.
                movedClip.resourceDataKeepingTrim(movedClip.originalData);
                movedClip.instrumentProcessingState = AudioClip::InstrumentProcessingState::None;
                processClipForInstrument(targetTrackIndex, movedIndex);
            } else {
                // Target is non-Voice AND clip already holds cached output for
                // it. Promote the cache to clip.data and settle the state so
                // the spinner doesn't stick on.
                movedClip.resourceDataKeepingTrim(movedClip.instrumentData);
                movedClip.instrumentProcessingState = AudioClip::InstrumentProcessingState::Done;
            }

            // The branches above may have swapped clip.data (revert-to-voice, or
            // promote a cached conversion), which staled the copied HQ stretch + wet
            // FX. Re-validate them so the moved clip keeps its effects, tempo, and
            // volume envelope. No-op when data was unchanged; skipped while the
            // non-Voice conversion above is in flight (onJobComplete handles that).
            reapplyClipPostProcessing(targetTrackIndex, static_cast<int>(movedIndex));
        }
    } else {
        return; // Invalid target track
    }

    // Symmetric overlay refresh: the source track may have lost its last
    // Queued clip (spinner needs to clear) and the target's state has changed.
    refreshTrackOverlay(sourceTrackIndex);
    if (sourceTrackIndex != targetTrackIndex) refreshTrackOverlay(targetTrackIndex);
    
    // Clear all drag previews before updating waveforms
    for (size_t i = 0; i < trackLanes.size(); i++) {
        if (i < trackLanes.size() && trackLanes[i]) {
            trackLanes[i]->clearDragPreview();
        }
    }
    
    // Update waveforms (with safety checks)
    for (size_t i = 0; i < trackLanes.size(); i++) {
        if (i < trackLanes.size() && trackLanes[i]) {
            if (auto* waveform = trackLanes[i]->getWaveformComponent()) {
                waveform->repaint();
            }
            trackLanes[i]->repaint();
        }
    }
    
    // Rebuild player
    if (playing || recording) {
        refreshPlayerTracksAfterEdit({sourceTrackIndex, targetTrackIndex});
    } else {
        player.clearTracks();
        for (const auto& track : tracks) {
            auto rendered = track.renderToBuffer();
            if (!rendered.empty()) {
                player.addTrack(rendered);
            }
        }
    }

    updateTrackContainerSize();

    // If moving to a different track, select the destination track
    if (sourceTrackIndex != targetTrackIndex) {
        onTrackSelect(targetTrackIndex);
    }
    
    if (statusLabel) {
        statusLabel->setText("Moved clip", juce::dontSendNotification);
        statusLabel->setColour(juce::Label::textColourId, getAccentColor());
    }
}
