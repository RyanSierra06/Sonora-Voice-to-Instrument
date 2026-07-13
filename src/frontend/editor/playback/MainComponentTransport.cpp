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

void MainComponent::onPlayClick() {
    if (audioLoading.load()) {
        // Project audio is still decoding in the background - ignore transport.
        return;
    }

    // A press while counting in cancels the count-in (nothing starts playing).
    if (countInActive) {
        cancelCountIn();
        return;
    }

    // Pressing play leaves any modal editor (restores the playhead) before starting
    // transport. (Safe: entering edit mode stops playback before setting the modal flag,
    // so this never fires during that path.)
    if (isEnvelopeEditing()) commitAndClearEnvelopeEditors();
    if (isNoteEditing()) commitAndClearNoteEditors();
    if (isFadeEditing()) commitAndClearFadeEditors();

    if (playing) {
        // Stop playback
        playing = false;
        player.stopPlayback();
        playbackTrackMapping.clear();
        stopMetronomeForTransportStop();
        // Update button text and color
        playButton->setButtonText("PLAY");
        playButton->setColour(juce::TextButton::buttonColourId, DAWColors::button);
        playButton->setColour(juce::TextButton::textColourOffId, DAWColors::text);
    } else if (!tracks.empty() && !recording) {  // Don't allow playback during recording
        // Render + arm playback. With the metronome on and a count-in set, count in first
        // (the prep happens now so the downbeat start is glitch-free); otherwise start now.
        if (!preparePlayback()) return;  // status already set on failure
        if (metronomeEnabled && countInBeats > 0) {
            beginCountIn(CountInMode::Play);
        } else {
            startPreparedPlayback();
        }
    } else {
        if (tracks.empty()) {
            statusLabel->setText("No tracks to play", juce::dontSendNotification);
            statusLabel->setColour(juce::Label::textColourId, DAWColors::warning);
        } else if (recording) {
            statusLabel->setText("Cannot play while recording", juce::dontSendNotification);
            statusLabel->setColour(juce::Label::textColourId, DAWColors::warning);
        }
    }
}

// Render all tracks into the player and clamp/seek to the playhead, but DON'T open the
// stream yet. Returns false (with a status message) when there's nothing to play.
bool MainComponent::preparePlayback() {
    // Maximum end position of all audio clips across all tracks
    int maxAudioEnd = 0;
    for (const auto& track : tracks) {
        maxAudioEnd = std::max(maxAudioEnd, track.getTotalLength());
    }

    // Prevent playback if the playhead is past where any recording exists
    if (playheadPosition >= maxAudioEnd && maxAudioEnd > 0) {
        statusLabel->setText("Cannot play: playhead is past end of audio", juce::dontSendNotification);
        statusLabel->setColour(juce::Label::textColourId, DAWColors::warning);
        return false;
    }

    // Rebuild player tracks - render clips to buffers, control via mute/volume
    player.clearTracks();
    playbackTrackMapping.clear();

    // Check if any track has solo enabled
    bool anySolo = false;
    for (const auto& track : tracks) {
        if (track.solo && !track.clips.empty()) { anySolo = true; break; }
    }

    // Add all tracks with clips, set mute based on solo/mute state
    for (size_t i = 0; i < tracks.size(); i++) {
        // Skip the track currently being recorded (if recording is active)
        if (recording && static_cast<int>(i) == recordingTrackIndex) continue;

        const auto& track = tracks[i];
        auto rendered = track.renderToBuffer();
        if (rendered.empty()) continue;

        bool shouldMute = anySolo ? (!track.solo || track.muted) : track.muted;
        size_t playerIndex = player.addTrack(rendered, track.volume, shouldMute);
        playbackTrackMapping[i] = playerIndex;
    }

    // Apply clip effects, then warm HQ stretches in the background (swap in seamlessly)
    applyAllClipEffectsToPlayer();
    warmStretchesForPlayback();

    if (player.getMaxLength() == 0) {
        statusLabel->setText("No audio data to play", juce::dontSendNotification);
        statusLabel->setColour(juce::Label::textColourId, DAWColors::warning);
        return false;
    }

    // Clamp playhead to valid range and seek there
    unsigned long maxLength = player.getMaxLength();
    if (static_cast<unsigned long>(playheadPosition) >= maxLength) {
        playheadPosition = static_cast<int>(maxLength - 1);
        if (playheadPosition < 0) playheadPosition = 0;
    }
    player.setPosition(static_cast<unsigned long>(playheadPosition));
    return true;
}

// Open the audio stream and flip the transport to PLAYING. Assumes preparePlayback()
// already rendered the tracks and seeked the playhead.
void MainComponent::startPreparedPlayback() {
    // Grid-lock the metronome to the timeline so its clicks line up with the ruler
    // from the playhead position onward (downbeats land on bar lines).
    if (metronomeEnabled) player.setMetronomePosition(static_cast<unsigned long>(playheadPosition));

    if (player.startPlayback()) {
        playing = true;
        playButton->setButtonText("STOP");
        playButton->setColour(juce::TextButton::buttonColourId, customAccentColor);
        playButton->setColour(juce::TextButton::textColourOffId, juce::Colours::white);
    } else {
        statusLabel->setText("Playback failed: audio device error", juce::dontSendNotification);
        statusLabel->setColour(juce::Label::textColourId, DAWColors::warning);
    }
}

void MainComponent::onMetronomeToggle() {
    if (!metronomeEnabled) {
        // Trying to start the metronome
        if (player.startMetronome()) {
            metronomeEnabled = true;
        }
        // If start failed, metronomeEnabled stays false
    } else {
        // Trying to stop the metronome
        player.stopMetronome();
        metronomeEnabled = false;
    }

    // Sync UI state with actual player state for robustness
    metronomeEnabled = player.isMetronomeRunning();
    metronomeButton->setActive(metronomeEnabled);

    // Auto-save settings when metronome state changes
    saveSettings();
}

void MainComponent::stopMetronomeForTransportStop() {
    // Stopping the transport (play/record) stops the metronome too; the user re-enables
    // it manually for the next pass. No-op if it wasn't running.
    if (!metronomeEnabled && !player.isMetronomeRunning()) return;
    player.stopMetronome();
    metronomeEnabled = false;
    if (metronomeButton) metronomeButton->setActive(false);
    saveSettings();
}

// --- DAW-style count-in -----------------------------------------------------
// beginCountIn arms a metronome-synced pre-roll; the timerCallback poll watches the
// metronome's sample clock and calls finishCountIn() on the beat to start the transport.
void MainComponent::beginCountIn(CountInMode mode) {
    // Callers gate on metronomeEnabled && countInBeats > 0.
    countInSamplesPerBeat = player.getSamplesPerBeat();
    if (countInSamplesPerBeat < 1.0) countInSamplesPerBeat = 1.0;

    // Snap the start DOWN to the bar at/before the playhead so the take begins on a
    // downbeat aligned with the timeline grid (e.g. beat 3 of bar 3 -> start of bar 3).
    // startRecordingNow / startPreparedPlayback then grid-lock the metronome to this
    // position, so its clicks line up with the ruler. (Snap only happens when counting in.)
    const double samplesPerBar = countInSamplesPerBeat * juce::jmax(1, timeSignatureNumerator);
    long snapped = static_cast<long>(std::floor(playheadPosition / samplesPerBar) * samplesPerBar);
    if (snapped < 0) snapped = 0;
    playheadPosition = static_cast<int>(snapped);
    player.setPosition(static_cast<unsigned long>(playheadPosition)); // Play path was prepped at the old pos

    // Realign the click grid so the count-in begins on a click now (reset the counter
    // without reopening the stream -> no audible glitch).
    if (player.isMetronomeRunning()) {
        player.resetMetronomeCount();
    } else if (player.startMetronome()) {
        metronomeEnabled = true;
        metronomeButton->setActive(true);
    }

    countInMode = mode;
    countInTargetSamples = static_cast<double>(countInBeats) * countInSamplesPerBeat;
    countInActive = true;
    countInLastBeatShown = countInBeats;

    if (playheadOverlay) playheadOverlay->setCountIn(true, countInBeats);
    repaint();
    if (playheadOverlay) playheadOverlay->repaint();
    // Status + button visuals are refreshed each tick by timerCallback (count-in aware).
}

void MainComponent::finishCountIn() {
    countInActive = false;
    countInLastBeatShown = -1;
    if (playheadOverlay) playheadOverlay->setCountIn(false, 0);

    if (countInMode == CountInMode::Record) {
        startRecordingNow();
    } else {
        startPreparedPlayback();
    }
}

void MainComponent::cancelCountIn() {
    countInActive = false;
    countInLastBeatShown = -1;
    if (playheadOverlay) playheadOverlay->setCountIn(false, 0);
    // Button visuals + status revert automatically on the next timer tick. Leave the
    // metronome running exactly as the user had it (we only realigned its counter).
    statusLabel->setText("Count-in cancelled", juce::dontSendNotification);
    statusLabel->setColour(juce::Label::textColourId, DAWColors::textDim);
}

void MainComponent::pushGridTempoToLanes() {
    for (auto& lane : trackLanes) {
        if (lane) {
            if (auto* waveform = lane->getWaveformComponent()) {
                waveform->setGridTempo(bpm, timeSignatureNumerator);
            }
        }
    }
}

void MainComponent::onBpmChange(float newBpm) {
    bpm = std::clamp(newBpm, 40.0f, 300.0f);
    player.setBPM(bpm);

    // Update transport bar BPM control
    bpmControl->setBpm(bpm);

    // Sync settings panel slider
    if (settingsPanel) {
        settingsPanel->updateBpmSlider(bpm);
    }

    // Re-space the bars/beats ruler and the in-lane beat grid for the new tempo.
    repaint();
    pushGridTempoToLanes();

    // Auto-save settings when BPM changes
    saveSettings();
}

void MainComponent::onProjectKeyChange(int keyRoot, juce::String scale) {
    // Overall project key. Affects only FUTURE voice-to-instrument conversions
    // (captured into the job at queue time); existing clips are never re-tuned.
    projectKeyRoot = (keyRoot >= 0 && keyRoot <= 11) ? keyRoot : -1;
    projectScale = (scale == "minor") ? "minor" : "major";

    // Sync settings panel combos (e.g. when changed programmatically)
    if (settingsPanel) {
        settingsPanel->updateProjectKey(projectKeyRoot, projectScale);
    }

    saveSettings();
}
