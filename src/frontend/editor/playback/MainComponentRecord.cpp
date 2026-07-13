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

void MainComponent::onRecordClick() {
    if (audioLoading.load()) {
        // Project audio is still decoding in the background - ignore transport.
        return;
    }
    // A press while counting in cancels the count-in (nothing gets recorded).
    if (countInActive) {
        cancelCountIn();
        return;
    }
    if (recording) {
        // Stop recording
        recording = false;
        recorder.stopRecording();
        stopMetronomeForTransportStop();
        const int targetTrackIndex = recordingTrackIndex >= 0 ? recordingTrackIndex : selectedTrackIndex;

        // Get the recorded audio data
        std::vector<float> recordedData = recorder.getRecordedData();
        if (!recordedData.empty() && std::abs(recorder.getSampleRate() - 44100.0) >= 1.0) {
            recordedData = resampleAudio(recordedData, recorder.getSampleRate(), 44100.0);
        }
        currentRecordingClip.data = recordedData;
        float recordedPeak = 0.0f;
        for (float sample : currentRecordingClip.data) {
            recordedPeak = std::max(recordedPeak, std::abs(sample));
        }
        const bool hasMeaningfulInput = recordedPeak > 0.0005f;

        recorder.clearPlaybackData();  // Clear overdub playback buffer
        recorder.setMonitoringEnabled(true);  // Re-enable for next session

        // Add the recorded clip to the track
        if (targetTrackIndex >= 0 && targetTrackIndex < static_cast<int>(tracks.size())) {
            if (!currentRecordingClip.data.empty()) {
                // Save undo state before adding recording
                saveUndoState("Record clip");
                
                // Trim or split any existing clips that overlap with the new
                // recording so clips never visually stack on top of each other.
                // handleClipCollisions preserves clip metadata (effects, fades,
                // clipVolume) on split remnants — the previous inline pass did not.
                handleClipCollisions(targetTrackIndex, currentRecordingClip);
                
                // Save original state before adding the clip (for expansion back to original)
                currentRecordingClip.originalData = currentRecordingClip.data;
                currentRecordingClip.originalStartPosition = currentRecordingClip.startPosition;

                // Clip is recorded "to" the current project tempo: that becomes its base
                // (plays 1x), and clipTempo starts equal so the tempo knob is relative to it.
                currentRecordingClip.baseTempo = bpm;
                currentRecordingClip.clipTempo = bpm;
                currentRecordingClip.applyTempoToSpeed();

                // Add the new recording clip
                tracks[targetTrackIndex].clips.push_back(currentRecordingClip);

                // Select the newly recorded clip (it's at the end of the clips vector)
                selectedTrackIndex = targetTrackIndex;
                selectedClipIndex = static_cast<int>(tracks[targetTrackIndex].clips.size()) - 1;

                // Process through voice-to-instrument if track has an instrument assigned
                if (tracks[targetTrackIndex].instrumentName != "Voice") {
                    processClipForInstrument(targetTrackIndex, tracks[targetTrackIndex].clips.size() - 1);
                }
            }

            // Clear waveform's recording clip reference
            if (targetTrackIndex < static_cast<int>(trackLanes.size())) {
                if (auto* waveform = trackLanes[targetTrackIndex]->getWaveformComponent()) {
                    waveform->setRecordingClip(nullptr);
                    waveform->setRecording(false);
                    waveform->repaint();
                }
            }
            
            if (!currentRecordingClip.data.empty()) {
                if (hasMeaningfulInput) {
                    statusLabel->setText("Recorded clip on " + juce::String(tracks[targetTrackIndex].name),
                                         juce::dontSendNotification);
                    statusLabel->setColour(juce::Label::textColourId, customAccentColor);
                } else {
                    statusLabel->setText("Recorded a silent or very quiet take. Check the selected input device and microphone level.",
                                         juce::dontSendNotification);
                    statusLabel->setColour(juce::Label::textColourId, DAWColors::warning);
                }
            } else {
                statusLabel->setText("No audio frames were captured. Check the selected input device and microphone permission.",
                                     juce::dontSendNotification);
                statusLabel->setColour(juce::Label::textColourId, DAWColors::warning);
            }

            // Rebuild player tracks
            // Recording auto-started overdub playback; stop both together so pressing
            // STOP on the record button is a clean stop of the whole transport.
            if (playing) {
                playing = false;
                player.stopPlayback();
                playbackTrackMapping.clear();
                playButton->setButtonText("PLAY");
                playButton->setColour(juce::TextButton::buttonColourId, DAWColors::button);
                playButton->setColour(juce::TextButton::textColourOffId, DAWColors::text);
            }

            // Rebuild player tracks for future playback (now including the new clip)
            player.clearTracks();
            for (const auto& track : tracks) {
                auto rendered = track.renderToBuffer();
                if (!rendered.empty()) {
                    player.addTrack(rendered);
                }
            }
            
            // Preserve scroll position when stopping recording
            // The viewport should stay where the recording ended, not jump back to the beginning
            const int preservedScrollX = trackViewport.getViewPositionX();
            const int preservedScrollY = trackViewport.getViewPositionY();
            
            updateTrackLanes();
            
            // Restore scroll position after updates to keep viewport at recording end position
            // Clamp to valid range in case container size changed
            int containerWidth = trackContainer.getWidth();
            int viewportWidth = trackViewport.getWidth();
            int maxScrollX = std::max(0, containerWidth - viewportWidth);
            int finalScrollX = std::min(preservedScrollX, maxScrollX);
            trackViewport.setViewPosition(finalScrollX, preservedScrollY);
        }
        
        // Clear recording clip
        currentRecordingClip = AudioClip();
        recordingTrackIndex = -1;

        // Update all waveforms and set selected clip to the newly recorded clip
        for (size_t i = 0; i < trackLanes.size(); i++) {
            if (auto* waveform = trackLanes[i]->getWaveformComponent()) {
                waveform->setRecording(false);
                // Select the newly recorded clip on the recording track, deselect on others
                waveform->setSelectedClipIndex(static_cast<int>(i) == selectedTrackIndex ? selectedClipIndex : -1);
            }
        }
        
        // Update button text and color
        recordButton->setButtonText("REC");
        recordButton->setColour(juce::TextButton::buttonColourId, DAWColors::button);
        recordButton->setColour(juce::TextButton::textColourOffId, DAWColors::text);
    } else if (selectedTrackIndex >= 0 && !playing) {  // Don't allow recording during playback
        // Permission should already be granted at app startup.
        // With the metronome on and a count-in set, count in first, then auto-start
        // recording on the beat (finishCountIn -> startRecordingNow). Otherwise start now.
        if (metronomeEnabled && countInBeats > 0) {
            beginCountIn(CountInMode::Record);
        } else {
            startRecordingNow();
        }
    }
}

void MainComponent::startRecordingNow() {
    if (!recording && selectedTrackIndex >= 0 && !playing) {  // Don't allow recording during playback
        // Grid-lock the metronome to the timeline so its clicks line up with the ruler
        // (and the recorded take) from the start position onward.
        if (metronomeEnabled) player.setMetronomePosition(static_cast<unsigned long>(playheadPosition));

        recording = true;
        recordingTrackIndex = selectedTrackIndex;
        recordingStartPosition = playheadPosition; // Remember where we started recording
        recordingStartTime = std::chrono::steady_clock::now();

        // Deselect all clips when starting recording
        selectedClipIndex = -1;
        for (size_t i = 0; i < trackLanes.size(); i++) {
            if (auto* waveform = trackLanes[i]->getWaveformComponent()) {
                waveform->setSelectedClipIndex(-1);
            }
        }

        // Create a new clip starting at the playhead position
        currentRecordingClip = AudioClip();
        currentRecordingClip.clipId = makeClipId();
        currentRecordingClip.startPosition = playheadPosition;
        currentRecordingClip.color = customAccentColor; // Use current accent color

        // Disable mic monitoring during recording
        recorder.setMonitoringEnabled(false);

        if (!recorder.startRecording()) {
            // Recording failed to start - revert all state
            recording = false;
            recordingTrackIndex = -1;
            recorder.setMonitoringEnabled(true);
            currentRecordingClip = AudioClip();
            statusLabel->setText("Recording failed: check microphone permissions and audio device",
                                 juce::dontSendNotification);
            statusLabel->setColour(juce::Label::textColourId, DAWColors::warning);
            repaint();
            return;
        }

        statusLabel->setText("Recording " + juce::String(tracks[recordingTrackIndex].name) + ": waiting for audio input...",
                             juce::dontSendNotification);
        statusLabel->setColour(juce::Label::textColourId, customAccentColor);

        recordButton->setButtonText("STOP");
        recordButton->setColour(juce::TextButton::buttonColourId, customAccentColor);
        recordButton->setColour(juce::TextButton::textColourOffId, juce::Colours::white);

        // Set waveform to recording state and provide the recording clip
        if (recordingTrackIndex >= 0 && recordingTrackIndex < static_cast<int>(trackLanes.size())) {
            if (auto* waveform = trackLanes[recordingTrackIndex]->getWaveformComponent()) {
                waveform->setRecordingClip(&currentRecordingClip);
                waveform->setRecording(true);
            }
        }

        // FL Studio-style overdub: play backing tracks (non-muted, solo-aware) from
        // the current playhead while recording, so the user can sing/play over them.
        startPlaybackDuringRecording();

        repaint();
    }
}

void MainComponent::prepareOverdubPlayback() {
    // Prepare a mixed buffer of all existing tracks (except the one being recorded)
    // This allows the user to hear backing tracks through the recorder's output during recording

    // Find the maximum length of all tracks
    int maxLength = 0;
    for (size_t i = 0; i < tracks.size(); i++) {
        if (static_cast<int>(i) == recordingTrackIndex) continue; // Skip recording track
        maxLength = std::max(maxLength, tracks[i].getTotalLength());
    }

    if (maxLength == 0) {
        recorder.clearPlaybackData();
        return;
    }

    // Create a mixed buffer
    std::vector<float> mixedBuffer(maxLength, 0.0f);

    // Check for solo state
    bool anySolo = false;
    for (const auto& track : tracks) {
        if (track.solo && !track.clips.empty()) {
            anySolo = true;
            break;
        }
    }

    // Mix all tracks (except the one being recorded)
    for (size_t i = 0; i < tracks.size(); i++) {
        if (static_cast<int>(i) == recordingTrackIndex) continue;

        const auto& track = tracks[i];

        // Apply solo/mute logic
        if (anySolo && (!track.solo || track.muted)) continue;
        if (!anySolo && track.muted) continue;

        // Mix this track's clips into the buffer
        for (const auto& clip : track.clips) {
            for (size_t j = 0; j < clip.data.size(); j++) {
                int pos = clip.startPosition + static_cast<int>(j);
                if (pos >= 0 && pos < maxLength) {
                    mixedBuffer[pos] += clip.data[j] * track.volume;
                }
            }
        }
    }

    // Pass the mixed buffer to the recorder, starting from playhead position
    recorder.setPlaybackData(mixedBuffer, static_cast<unsigned long>(playheadPosition));
}

void MainComponent::startPlaybackDuringRecording() {
    // FL Studio behavior: Auto-start playback of existing tracks when recording begins
    // This allows users to hear backing tracks while recording a new one
    playing = true;
    player.clearTracks();
    playbackTrackMapping.clear();

    // Check for solo state
    bool anySolo = false;
    for (const auto& track : tracks) {
        if (track.solo && !track.clips.empty()) {
            anySolo = true;
            break;
        }
    }

    // Add all tracks EXCEPT the one being recorded
    for (size_t i = 0; i < tracks.size(); i++) {
        // Skip the track currently being recorded
        if (static_cast<int>(i) == recordingTrackIndex) {
            continue;
        }

        const auto& track = tracks[i];
        auto rendered = track.renderToBuffer();
        if (rendered.empty()) continue;

        // Apply solo/mute logic
        bool shouldMute = false;
        if (anySolo) {
            shouldMute = !track.solo || track.muted;
        } else {
            shouldMute = track.muted;
        }

        size_t playerIndex = player.addTrack(rendered, track.volume, shouldMute);
        playbackTrackMapping[i] = playerIndex;
    }

    // Apply clip effects to player tracks before starting playback
    applyAllClipEffectsToPlayer();

    // Start playback from current playhead position
    if (player.getMaxLength() > 0) {
        player.setPosition(static_cast<unsigned long>(playheadPosition));
        player.startPlayback();
        playButton->setButtonText("STOP");
        playButton->setColour(juce::TextButton::buttonColourId, customAccentColor);
        playButton->setColour(juce::TextButton::textColourOffId, juce::Colours::white);
    }
}
