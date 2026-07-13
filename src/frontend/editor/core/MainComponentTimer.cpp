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



void MainComponent::timerCallback() {
    // "Analyzing notes…" spinner: advance the arc and repaint the note-edit lane only
    // while a detect-only pass is in flight (single branch cost otherwise). 0.09 rad
    // per 60 FPS tick == TrackConversionOverlay's 0.18 rad per 30 FPS frame.
    if (noteEditAnalyzing) {
        noteSpinnerAngle += 0.09f;
        const float twoPi = juce::MathConstants<float>::twoPi;
        if (noteSpinnerAngle > twoPi) noteSpinnerAngle -= twoPi;
        if (noteEditTrack >= 0 && noteEditTrack < static_cast<int>(trackLanes.size())
            && trackLanes[noteEditTrack]) {
            if (auto* w = trackLanes[noteEditTrack]->getWaveformComponent()) w->repaint();
        }
    }

    // DAW-style count-in: poll the metronome's own sample clock so the auto-start lands
    // on the beat. When the counted bars elapse, finishCountIn() flips the transport to
    // recording/playback (handled by the rest of this tick).
    if (countInActive) {
        unsigned long pos = player.getMetronomePosition();
        if (static_cast<double>(pos) >= countInTargetSamples) {
            finishCountIn();
        } else {
            int beatsElapsed = static_cast<int>(static_cast<double>(pos) / countInSamplesPerBeat);
            int remaining = countInBeats - beatsElapsed;
            if (remaining < 1) remaining = 1;
            if (remaining != countInLastBeatShown) {
                countInLastBeatShown = remaining;
                if (playheadOverlay) playheadOverlay->setCountIn(true, remaining);
            }
        }
    }

    // Bottom horizontal scrollbar drag-to-extend: while the user holds the scrollbar
    // thumb pinned at the far right, keep growing the timeline and scroll into the new
    // empty space. Driven by the timer (not scrollBarMoved) so it continues even when
    // the mouse is held perfectly still. Disabled during recording (matches the manual-
    // scroll guard in scrollBarMoved).
    if (isDraggingHScrollbar && !recording) {
        int viewportW = trackViewport.getWidth();
        int maxScrollX = std::max(0, trackContainer.getWidth() - viewportW);

        // Thumb held pinned at the far right -> keep expanding, even while the mouse is held
        // perfectly still, so users on small trackpads don't have to keep scrolling.
        bool thumbAtRight = trackViewport.getViewPositionX() >= maxScrollX - 2;

        if (thumbAtRight) {
            const int growStep = 30; // ~1800 px/sec at 60 FPS (tunable)
            requestedTimelineWidth = std::max(requestedTimelineWidth,
                                              trackContainer.getWidth()) + growStep;
            updateTrackContainerSize();                 // grows container + track lanes
            int newMax = std::max(0, trackContainer.getWidth() - viewportW);
            trackViewport.setViewPosition(newMax, trackViewport.getViewPositionY()); // follow right
            if (playheadOverlay) playheadOverlay->repaint();
        }
    }

    // ---- Conversion watchdog (self-healing safety net) ----
    // Invariant: a clip is Queued/Processing iff a real job (queued or in-flight) exists
    // for it. Rapid undo/redo + compound edits can theoretically leave the flag set with no
    // job to ever clear it -> the "Converting…" spinner hangs forever. Each ~500ms scan,
    // any clip whose flag is set but has no live job is tracked; once that mismatch has held
    // past a short grace window (so we never race a job's in-flight->complete handoff or
    // interrupt a genuine conversion), resolve it: re-drive if its track still wants the
    // conversion (so it actually finishes), else clear the flag.
    if (instrumentProcessor) {
        const double nowMs = juce::Time::getMillisecondCounterHiRes();
        if (nowMs - lastConvWatchdogMs >= 500.0) {
            lastConvWatchdogMs = nowMs;
            constexpr double GRACE_MS = 1000.0;
            std::unordered_map<uint64_t, double> stillDangling;
            std::vector<std::pair<size_t, size_t>> toResolve;  // resolve after the scan
            for (size_t t = 0; t < tracks.size(); ++t) {
                for (size_t c = 0; c < tracks[t].clips.size(); ++c) {
                    const auto& clip = tracks[t].clips[c];
                    if (clip.isFxClip) continue;
                    const auto s = clip.instrumentProcessingState;
                    if (s != AudioClip::InstrumentProcessingState::Queued &&
                        s != AudioClip::InstrumentProcessingState::Processing)
                        continue;
                    if (instrumentProcessor->hasJobForClip(clip.clipId)) continue;  // real job
                    auto it = danglingConvSince.find(clip.clipId);
                    const double since = (it != danglingConvSince.end()) ? it->second : nowMs;
                    stillDangling[clip.clipId] = since;
                    if (nowMs - since >= GRACE_MS) toResolve.emplace_back(t, c);
                }
            }
            danglingConvSince.swap(stillDangling);  // forget clips that recovered/disappeared
            for (const auto& tc : toResolve) {
                const size_t t = tc.first, c = tc.second;
                if (t >= tracks.size() || c >= tracks[t].clips.size()) continue;
                auto& clip = tracks[t].clips[c];
                danglingConvSince.erase(clip.clipId);
                if (clipNeedsConversion(t, clip)) {
                    processClipForInstrument(t, c);  // re-drive so the conversion finishes
                } else {
                    clip.instrumentProcessingState = clip.instrumentData.empty()
                        ? AudioClip::InstrumentProcessingState::None
                        : AudioClip::InstrumentProcessingState::Done;
                    refreshTrackOverlay(t);
                }
            }
        }
    }

    // Check for pending drags and repaint so the threshold-crossing highlight appears promptly
    // This ensures the highlight appears even if the mouse hasn't moved
    bool anyConverting = false;
    for (size_t i = 0; i < trackLanes.size(); i++) {
        if (i >= trackLanes.size() || !trackLanes[i]) {
            continue;
        }

        const bool trackConverting = trackIsConverting(i);
        if (trackConverting) anyConverting = true;

        if (auto* waveform = trackLanes[i]->getWaveformComponent()) {
            if (waveform->hasPendingDrag()) {
                // Repaint to keep drag-threshold feedback responsive
                waveform->repaint();
            } else if (trackConverting) {
                // Drive the per-clip spinner animation. No-op for tracks with
                // no converting clips, so idle tracks pay nothing.
                waveform->repaint();
            }
        }
    }

    // Keep the conversion overlay anchored to its track even if the viewport
    // moved through some path that didn't go through scrollBarMoved (e.g.,
    // playback auto-scrolling). Cheap when nothing is converting.
    if (anyConverting) {
        updateTrackOverlayBounds();
    }

    // Drive the transient octave-shift bar bump (only while it's active — ~220 ms).
    if (isNoteEditing())
        if (auto* w = noteEditWaveform())
            if (w->isNoteShiftFlashActive())
                w->repaint();

    // Handle continuous playhead movement when arrow keys are held
    if (!recording) {
        // Check if arrow keys are currently held (using JUCE's key state check)
        bool leftKeyDown = juce::KeyPress::isKeyCurrentlyDown(juce::KeyPress::leftKey);
        bool rightKeyDown = juce::KeyPress::isKeyCurrentlyDown(juce::KeyPress::rightKey);
        
        // Update held state
        if (leftKeyDown && !leftArrowHeld) {
            // Key just pressed - start tracking
            leftArrowHeld = true;
            rightArrowHeld = false;
            arrowKeyPressTime = std::chrono::steady_clock::now();
            arrowKeyInitialPress = true;
        } else if (rightKeyDown && !rightArrowHeld) {
            // Key just pressed - start tracking
            rightArrowHeld = true;
            leftArrowHeld = false;
            arrowKeyPressTime = std::chrono::steady_clock::now();
            arrowKeyInitialPress = true;
        } else if (!leftKeyDown && !rightKeyDown) {
            // Both keys released
            leftArrowHeld = false;
            rightArrowHeld = false;
        }
        
        // Handle continuous movement if key is held
        if (leftArrowHeld || rightArrowHeld) {
            try {
                auto now = std::chrono::steady_clock::now();
                auto elapsed = std::chrono::duration<float>(now - arrowKeyPressTime).count();
                
                // Initial delay before continuous movement starts (0.3 seconds)
                const float INITIAL_DELAY = 0.3f;
                const float REPEAT_INTERVAL = 0.05f; // Move every 50ms when held
                
                if (arrowKeyInitialPress && elapsed >= INITIAL_DELAY) {
                    // Switch to continuous mode after initial delay
                    arrowKeyInitialPress = false;
                    arrowKeyPressTime = now; // Reset timer for repeat interval
                }
                
                // Move playhead continuously if past initial delay
                if (!arrowKeyInitialPress) {
                    auto timeSinceLastMove = std::chrono::duration<float>(now - arrowKeyPressTime).count();
                    if (timeSinceLastMove >= REPEAT_INTERVAL) {
                        const int SAMPLE_RATE = 44100;
                        const int CONTINUOUS_INCREMENT = SAMPLE_RATE / 20; // 0.05 seconds per move
                        
                        const float PIXELS_PER_SAMPLE = 120.0f / 44100.0f;
                        int viewportWidth = trackViewport.getWidth();
                        int currentScrollX = trackViewport.getViewPositionX();
                        
                        if (leftArrowHeld && leftKeyDown) {
                            int newPosition = playheadPosition - CONTINUOUS_INCREMENT;
                            newPosition = std::max(0, newPosition);
                            
                            // Check if new position would be outside visible bounds
                            // Playhead is drawn at: (playheadPosition * PIXELS_PER_SAMPLE) - scrollX + 4
                            int newPlayheadPixelX = static_cast<int>(newPosition * PIXELS_PER_SAMPLE) - currentScrollX + 4;
                            
                            if (newPlayheadPixelX < 0) {
                                // Would go off left edge - try to scroll left
                                int targetScrollX = static_cast<int>(newPosition * PIXELS_PER_SAMPLE) + 4;
                                targetScrollX = std::max(0, targetScrollX);
                                trackViewport.setViewPosition(targetScrollX, trackViewport.getViewPositionY());
                                playheadPosition = newPosition;
                            } else if (newPlayheadPixelX > viewportWidth) {
                                // Would go off right edge - clamp to visible
                                int maxVisibleSample = static_cast<int>((currentScrollX + viewportWidth - 4) / PIXELS_PER_SAMPLE);
                                playheadPosition = maxVisibleSample;
                            } else {
                                // Stays visible
                                playheadPosition = newPosition;
                            }
                        } else if (rightArrowHeld && rightKeyDown) {
                            // Calculate maximum playhead position based on scrollable container width
                            // Use the actual container width to determine the maximum scrollable position
                            const int SAMPLE_RATE = 44100;
                            int containerWidth = trackContainer.getWidth();
                            // Subtract TRACK_CONTROLS_WIDTH and padding to get the actual waveform width
                            int waveformWidth = containerWidth - TRACK_CONTROLS_WIDTH - 48; // 48px for padding/margins
                            // Calculate maximum position based on scrollable width
                            // Add 2 seconds buffer to account for spacing
                            const int BUFFER_SECONDS = 2;
                            const int BUFFER_SAMPLES = SAMPLE_RATE * BUFFER_SECONDS; // 2 seconds worth of samples
                            int maxContentPosition = static_cast<int>((waveformWidth - 4) / PIXELS_PER_SAMPLE) + BUFFER_SAMPLES;
                            
                            int newPosition = playheadPosition + CONTINUOUS_INCREMENT;
                            
                            // Subtract THREE increments to stop three presses earlier than the maximum
                            // This ensures the playhead stops one more click earlier than it currently does
                            if (maxContentPosition > 0) {
                                int effectiveMaxPosition = maxContentPosition - (CONTINUOUS_INCREMENT * 3);
                                // Ensure effectiveMaxPosition is not negative
                                if (effectiveMaxPosition < 0) effectiveMaxPosition = 0;
                                newPosition = std::min(effectiveMaxPosition, newPosition);
                            }
                            
                            // Check if new position would be outside visible bounds
                            // Add small padding (20px) from right edge to prevent playhead from going too close to edge
                            const int RIGHT_EDGE_PADDING = 20;
                            int newPlayheadPixelX = static_cast<int>(newPosition * PIXELS_PER_SAMPLE) - currentScrollX + 4;
                            
                            if (newPlayheadPixelX > viewportWidth - RIGHT_EDGE_PADDING) {
                                // Would go off right edge - try to scroll right
                                int targetScrollX = static_cast<int>(newPosition * PIXELS_PER_SAMPLE) - viewportWidth + RIGHT_EDGE_PADDING + 4;
                                targetScrollX = std::max(0, targetScrollX);
                                
                                // Don't scroll past the content
                                if (maxContentPosition > 0) {
                                    int maxContentPixelX = static_cast<int>(maxContentPosition * PIXELS_PER_SAMPLE) + 4;
                                    int maxScrollX = std::max(0, maxContentPixelX - viewportWidth);
                                    targetScrollX = std::min(targetScrollX, maxScrollX);
                                }
                                
                                trackViewport.setViewPosition(targetScrollX, trackViewport.getViewPositionY());
                                playheadPosition = newPosition;
                            } else if (newPlayheadPixelX < 0) {
                                // Would go off left edge - clamp to visible
                                int minVisibleSample = std::max(0, static_cast<int>((currentScrollX - 4) / PIXELS_PER_SAMPLE));
                                playheadPosition = minVisibleSample;
                            } else {
                                // Stays visible
                                playheadPosition = newPosition;
                            }
                        }
                        
                        // If playing, seek to new position
                        if (playing) {
                            try {
                                player.setPosition(static_cast<unsigned long>(playheadPosition));
                            } catch (...) {
                                // If seek fails, just continue
                            }
                        }
                        
                        // Update UI
                        repaint();
                        if (playheadOverlay) playheadOverlay->repaint();
                        
                        // Reset timer for next move
                        arrowKeyPressTime = now;
                    }
                }
            } catch (...) {
                // If timing calculation fails, just continue
            }
        }
    }
    
    // Count-in status takes precedence (we're neither recording nor playing yet).
    if (countInActive) {
        statusLabel->setText("Count-in: " + juce::String(countInLastBeatShown > 0 ? countInLastBeatShown : countInBeats),
                             juce::dontSendNotification);
        statusLabel->setColour(juce::Label::textColourId, customAccentColor);
    }
    // Update recording visualization
    else if (recording) {
        std::vector<float> currentBuffer = recorder.getCurrentBuffer();
        const size_t recordedSampleCount = recorder.getRecordedSampleCount();
        const int activeRecordingTrack = recordingTrackIndex >= 0 ? recordingTrackIndex : selectedTrackIndex;

        if (activeRecordingTrack >= 0 && activeRecordingTrack < static_cast<int>(tracks.size())) {
            // Update the current recording clip's data
            currentRecordingClip.data = currentBuffer;
            
            // Update playhead to follow recording
            playheadPosition = currentRecordingClip.startPosition + static_cast<int>(currentBuffer.size());
            
            // Update the waveform component
            if (activeRecordingTrack < static_cast<int>(trackLanes.size())) {
                if (auto* waveform = trackLanes[activeRecordingTrack]->getWaveformComponent()) {
                    waveform->setRecordingClip(&currentRecordingClip);
                    waveform->setRecording(true);
                    waveform->repaint();
                }
            }
            
            // Now update container size
            updateTrackContainerSize();
            
            // During recording: always follow the playhead
            const float PIXELS_PER_SAMPLE = 120.0f / 44100.0f;
            int playheadPixelX = static_cast<int>(playheadPosition * PIXELS_PER_SAMPLE) + 4; // 4px margin
            int viewportWidth = trackViewport.getWidth();
            int currentScrollX = trackViewport.getViewPositionX();
            
            // Keep playhead visible with padding on the right
            int viewRightEdge = currentScrollX + viewportWidth;
            if (playheadPixelX > viewRightEdge - 100) {
                int targetScrollX = playheadPixelX - viewportWidth + 100;
                int newScrollX = currentScrollX + (targetScrollX - currentScrollX + 2) / 3;
                newScrollX = std::max(0, newScrollX);
                trackViewport.setViewPosition(newScrollX, trackViewport.getViewPositionY());
            }
            
            // Repaint to update timeline and playhead
            repaint();
            if (playheadOverlay) playheadOverlay->repaint();
        }
        
        // Update status with timer
        auto now = std::chrono::steady_clock::now();
        auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(now - recordingStartTime);
        int seconds = elapsed.count() / 1000;
        int minutes = seconds / 60;
        seconds %= 60;
        int milliseconds = (elapsed.count() % 1000) / 100;
        
        std::ostringstream oss;
        oss << std::setfill('0') << std::setw(2) << minutes << ":"
            << std::setfill('0') << std::setw(2) << seconds << "."
            << milliseconds;
        const int inputPercent = juce::jlimit(0, 100, static_cast<int>(std::round(recorder.getInputLevel() * 100.0f)));
        juce::String status = "Recording";
        if (activeRecordingTrack >= 0 && activeRecordingTrack < static_cast<int>(tracks.size())) {
            status += " " + juce::String(tracks[activeRecordingTrack].name);
        }
        status += ": " + juce::String(oss.str());
        if (recordedSampleCount == 0) {
            status += " | Waiting for audio input...";
        } else {
            status += " | Input " + juce::String(inputPercent) + "%";
            status += inputPercent > 0 ? " | Capturing audio" : " | Capturing take";
        }
        statusLabel->setText(status, juce::dontSendNotification);
        statusLabel->setColour(juce::Label::textColourId, customAccentColor);
    } else if (playing) {
        // Update playhead position during playback
        playheadPosition = static_cast<int>(player.getPosition());
        
        // Check if playback has finished
        if (!player.isPlaying()) {
            playing = false;
            player.stopPlayback(); // Reset AudioPlayer state so it can be started again
            playbackTrackMapping.clear();
            stopMetronomeForTransportStop();
            playButton->setButtonText("PLAY");
            playButton->setColour(juce::TextButton::buttonColourId, DAWColors::button);
            playButton->setColour(juce::TextButton::textColourOffId, DAWColors::text);
        }
        
        statusLabel->setText("Playing", juce::dontSendNotification);
        statusLabel->setColour(juce::Label::textColourId, customAccentColor);
        // Perf: only repaint the playhead strip, not the whole transparent overlay (which would
        // force every clip beneath it to redraw 60x/sec and stutter the playhead with many clips).
        if (playheadOverlay) playheadOverlay->repaintPlayheadStrip();
    } else {
        if (selectedTrackIndex >= 0 && selectedTrackIndex < static_cast<int>(tracks.size())) {
            juce::String status = juce::String(tracks.size()) + " track" + (tracks.size() != 1 ? "s" : "");
            status += " | Selected: " + juce::String(tracks[selectedTrackIndex].name);
            if (tracks[selectedTrackIndex].clips.empty()) {
                status += " (Empty)";
            } else {
                status += " (" + juce::String(tracks[selectedTrackIndex].clips.size()) + " clips)";
            }
            statusLabel->setText(status, juce::dontSendNotification);
            statusLabel->setColour(juce::Label::textColourId, DAWColors::text);
        } else {
            statusLabel->setText(juce::String(tracks.size()) + " track" + (tracks.size() != 1 ? "s" : "") + " • Select a track to record", juce::dontSendNotification);
            statusLabel->setColour(juce::Label::textColourId, DAWColors::textDim);
        }
    }
    
    // Update record button state and text
    recordButton->setEnabled(selectedTrackIndex >= 0 || recording || countInActive);
    if (countInActive && countInMode == CountInMode::Record) {
        // Counting in: show the beats remaining, accent-flashed.
        recordButton->setButtonText(juce::String(countInLastBeatShown > 0 ? countInLastBeatShown : countInBeats));
        recordButton->setColour(juce::TextButton::buttonColourId, customAccentColor);
        recordButton->setColour(juce::TextButton::textColourOffId, juce::Colours::white);
    } else if (recording) {
        recordButton->setButtonText("STOP");
        recordButton->setColour(juce::TextButton::buttonColourId, customAccentColor);
        recordButton->setColour(juce::TextButton::textColourOffId, juce::Colours::white);
    } else {
        recordButton->setButtonText("REC");
        if (selectedTrackIndex < 0) {
            recordButton->setColour(juce::TextButton::buttonColourId, DAWColors::button);
            recordButton->setColour(juce::TextButton::textColourOffId, DAWColors::textDim);
        } else {
            recordButton->setColour(juce::TextButton::buttonColourId, DAWColors::button);
            recordButton->setColour(juce::TextButton::textColourOffId, DAWColors::text);
        }
    }

    // Update play button state and text. While recording, backing tracks play
    // for monitoring but we keep the play button visually in its PLAY look —
    // recording is REC's domain and PLAY shouldn't read as "selected" too.
    if (countInActive && countInMode == CountInMode::Play) {
        // Counting in: show the beats remaining, accent-flashed.
        playButton->setButtonText(juce::String(countInLastBeatShown > 0 ? countInLastBeatShown : countInBeats));
        playButton->setColour(juce::TextButton::buttonColourId, customAccentColor);
        playButton->setColour(juce::TextButton::textColourOffId, juce::Colours::white);
    } else if (playing && !recording) {
        playButton->setButtonText("STOP");
        playButton->setColour(juce::TextButton::buttonColourId, customAccentColor);
        playButton->setColour(juce::TextButton::textColourOffId, juce::Colours::white);
    } else {
        playButton->setButtonText("PLAY");
        playButton->setColour(juce::TextButton::buttonColourId, DAWColors::button);
        playButton->setColour(juce::TextButton::textColourOffId, DAWColors::text);
    }

    // Sync metronome UI state with actual player state
    // This catches any case where the metronome stopped unexpectedly
    bool actualMetronomeState = player.isMetronomeRunning();
    if (metronomeEnabled != actualMetronomeState) {
        metronomeEnabled = actualMetronomeState;
        metronomeButton->setActive(metronomeEnabled);
    }

    // Handle cross-track clip dragging (check mouse position during drag)
    bool anyWaveformDragging = false;
    
    // Safety check: ensure trackLanes and tracks are in sync
    if (trackLanes.size() == tracks.size()) {
        for (size_t i = 0; i < trackLanes.size(); i++) {
            // Safety check
            if (i >= trackLanes.size() || !trackLanes[i]) {
                continue;
            }
            
            if (auto* waveform = trackLanes[i]->getWaveformComponent()) {
                if (waveform->isDraggingClip()) {
                    anyWaveformDragging = true;
                    isDraggingClip = true;
                    draggingSourceTrackIndex = i;
                    draggingClipIndex = waveform->getDraggingClipIndex();
                    draggingNewPosition = waveform->getDragPosition();
                    
                    // Safety check: ensure clip index is valid
                    if (draggingClipIndex < 0 || i >= tracks.size() || 
                        draggingClipIndex >= static_cast<int>(tracks[i].clips.size())) {
                        // Invalid drag state, reset
                        isDraggingClip = false;
                        maxContainerWidthReached = 0; // Reset maximum width tracker
                        break;
                    }
                    
                    // Check which track the mouse is currently over (using global position)
                    try {
                        juce::Point<int> globalMousePos = juce::Desktop::getInstance().getMousePosition();
                        juce::Point<int> localMousePos = trackViewport.getLocalPoint(nullptr, globalMousePos);
                        juce::Point<int> containerMousePos = trackContainer.getLocalPoint(&trackViewport, localMousePos);
                        
                        // FIRST: Clear all previews to remove ghost copies
                        for (size_t k = 0; k < trackLanes.size(); k++) {
                            if (k < trackLanes.size() && trackLanes[k]) {
                                trackLanes[k]->clearDragPreview();
                            }
                        }
                        
                        // THEN: Find which track lane contains the mouse and set preview only on that track
                        for (size_t j = 0; j < trackLanes.size(); j++) {
                            // Safety check
                            if (j >= trackLanes.size() || !trackLanes[j]) {
                                continue;
                            }
                            
                            if (trackLanes[j]->getBounds().contains(containerMousePos)) {
                                draggingTargetTrackIndex = j;
                                
                                // Calculate position in target track based on mouse X position
                                const float PIXELS_PER_SAMPLE = 120.0f / 44100.0f;
                                int calculatedPosition;
                                
                                // Calculate position directly from mouse X coordinate
                                // This ensures the preview follows the cursor accurately
                                if (j == i && waveform) {
                                    // Same track: use waveform's drag position (already calculated from mouse)
                                    calculatedPosition = waveform->getDragPosition();
                                } else {
                                    // Cross-track: calculate directly from mouse position
                                    // Get mouse position relative to the target track's waveform component for accurate calculation
                                    if (auto* targetWaveform = trackLanes[j]->getWaveformComponent()) {
                                        // Convert mouse position to waveform component local coordinates
                                        juce::Point<int> waveformLocalPos = targetWaveform->getLocalPoint(&trackContainer, containerMousePos);
                                        
                                        // Calculate position in waveform component space (same coordinate system as dragOffsetX)
                                        // This ensures dragOffsetX works correctly regardless of scroll position
                                        int waveformX = waveformLocalPos.x;
                                        
                                        // Get the original clip's start position in waveform component space
                                        // dragOffsetX was calculated as: e.x - clipStartX (both in waveform component space)
                                        // So we need to calculate the new position in the same coordinate system
                                        int newPositionInWaveformSpace = waveformX - draggingClipOffsetX;
                                        
                                        // Convert to sample position
                                        calculatedPosition = std::max(0, static_cast<int>(newPositionInWaveformSpace / PIXELS_PER_SAMPLE));
                                    } else {
                                        // Fallback: use lane position (less accurate but works)
                                        juce::Point<int> lanePos = trackLanes[j]->getLocalPoint(&trackContainer, containerMousePos);
                                        int scrollX = trackViewport.getViewPositionX();
                                        if (scrollX < 0) scrollX = 0;
                                        int absoluteX = lanePos.x + scrollX;
                                        int adjustedX = absoluteX - draggingClipOffsetX;
                                        calculatedPosition = std::max(0, static_cast<int>(adjustedX / PIXELS_PER_SAMPLE));
                                    }
                                }
                                
                                draggingNewPosition = calculatedPosition;
                                
                                // For cross-track dragging: hide original clip and show actual clip on target track
                                // For same-track dragging: clip position is updated directly in onClipDrag
                                if (j != i && draggingClipIndex >= 0 && i < tracks.size() && 
                                    draggingClipIndex < static_cast<int>(tracks[i].clips.size())) {
                                    // Cross-track: show the ACTUAL clip on target track (not a preview)
                                    // This makes it look like the clip is physically moving
                                    isCrossTrackDrag = true;
                                    // Set preview on target track's waveform component
                                    trackLanes[j]->setDragPreview(&draggingClipCopy, calculatedPosition);
                                    
                                    // Restore original position on source track to keep it hidden
                                    // The source track's WaveformComponent will skip drawing it via callback
                                    if (i < tracks.size() && 
                                        draggingClipIndex < static_cast<int>(tracks[i].clips.size()) &&
                                        !draggingClipCopy.data.empty()) {
                                        tracks[i].clips[draggingClipIndex].startPosition = draggingClipCopy.startPosition;
                                    }
                                } else if (j == i) {
                                    // Same-track: clear preview, clip position is updated directly in onClipDrag
                                    isCrossTrackDrag = false;
                                    trackLanes[j]->clearDragPreview();
                                }
                                break; // Found target track, stop searching
                            }
                        }
                    } catch (...) {
                        // If coordinate conversion fails, just continue with current drag state
                    }
                    
                    // Repaint to show drag preview (with safety checks)
                    repaint();
                    for (size_t k = 0; k < trackLanes.size(); k++) {
                        if (k < trackLanes.size() && trackLanes[k]) {
                            trackLanes[k]->repaint();
                        }
                    }
                    break;
                }
            }
        }
    }
    
    if (!anyWaveformDragging && isDraggingClip) {
        // Drag ended - clear all previews and reset drag state
        for (size_t i = 0; i < trackLanes.size(); i++) {
            if (i < trackLanes.size() && trackLanes[i]) {
                trackLanes[i]->clearDragPreview();
                // Also reset waveform drag state if it exists
                if (auto* waveform = trackLanes[i]->getWaveformComponent()) {
                    if (waveform->isDraggingClip()) {
                        // Force reset by calling mouseUp if needed, or just repaint
                        waveform->repaint();
                    }
                }
            }
        }
        isDraggingClip = false;
        draggingSourceTrackIndex = 0;
        draggingClipIndex = -1;
        draggingTargetTrackIndex = 0;
        maxContainerWidthReached = 0; // Reset maximum width tracker
        draggingNewPosition = 0;
        
        // Force repaint of all track lanes to clear any remaining previews
        repaint();
        for (size_t i = 0; i < trackLanes.size(); i++) {
            if (i < trackLanes.size() && trackLanes[i]) {
                trackLanes[i]->repaint();
            }
        }
    }
}
