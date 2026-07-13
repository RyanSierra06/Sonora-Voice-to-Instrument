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

void MainComponent::rebuildPlayerTracksWithNewRecording() {
    // Called when recording stops while playback is active
    // Rebuilds the player to include the newly recorded clip
    player.stopPlayback();
    player.clearTracks();
    playbackTrackMapping.clear();

    bool anySolo = false;
    for (const auto& track : tracks) {
        if (track.solo && !track.clips.empty()) {
            anySolo = true;
            break;
        }
    }

    // Add all tracks INCLUDING the newly recorded one
    for (size_t i = 0; i < tracks.size(); i++) {
        const auto& track = tracks[i];
        auto rendered = track.renderToBuffer();
        if (rendered.empty()) continue;

        bool shouldMute = anySolo ? (!track.solo || track.muted) : track.muted;
        size_t playerIndex = player.addTrack(rendered, track.volume, shouldMute);
        playbackTrackMapping[i] = playerIndex;
    }

    // Apply clip effects to player tracks before resuming playback
    applyAllClipEffectsToPlayer();

    // Resume playback from where we were
    if (player.getMaxLength() > 0) {
        player.setPosition(static_cast<unsigned long>(playheadPosition));
        player.startPlayback();
    }
}

void MainComponent::rebuildPlayerTracksInPlace() {
    // Rebuild player tracks without interrupting playback: render every track's new
    // buffer FIRST (the old ones keep playing), then swap them into the player in one
    // atomic step. No clear window, so the audio callback never sees an empty player
    // (silence gap / spurious end-of-song stop) and the position is never reset.

    // Check if any track has solo enabled
    bool anySolo = false;
    for (const auto& track : tracks) {
        if (track.solo && !track.clips.empty()) {
            anySolo = true;
            break;
        }
    }

    // Render all tracks with clips
    std::vector<AudioPlayer::PlayerTrackInit> inits;
    std::map<size_t, size_t> newMapping;
    for (size_t i = 0; i < tracks.size(); i++) {
        // Skip the track being recorded to (if recording)
        if (recording && static_cast<int>(i) == recordingTrackIndex) {
            continue;
        }

        const auto& track = tracks[i];
        auto rendered = track.renderToBuffer();
        if (rendered.empty()) continue;

        bool shouldMute = false;
        if (anySolo) {
            shouldMute = !track.solo || track.muted;
        } else {
            shouldMute = track.muted;
        }

        newMapping[i] = inits.size();
        inits.push_back({std::move(rendered), track.volume, shouldMute});
    }

    player.replaceAllTracks(std::move(inits));
    playbackTrackMapping = std::move(newMapping);

    // Apply clip effects to player tracks
    applyAllClipEffectsToPlayer();

    // Upgrade any tempo-changed clips to the HQ stretch in the background.
    warmStretchesForPlayback();

    // If recording, also rebuild overdub playback data
    if (recording) {
        prepareOverdubPlayback();
    }
}

// Rebuild ONLY one track's player buffer in place — used when a single-clip conversion/note-edit
// render lands, so we don't re-render EVERY track (the O(all tracks) message-thread stall). Falls
// back to the full rebuild whenever a scoped swap would be unsafe.
void MainComponent::rebuildPlayerTrackInPlace(size_t trackIndex) {
    refreshPlayerTracksAfterEdit({trackIndex});
}

// Refresh the given tracks' player buffers after a structural edit while playing/recording,
// re-rendering ONLY the affected tracks so edits mid-playback don't stall the message thread
// (which also drives the playhead). Falls back to ONE full in-place rebuild whenever a scoped
// swap would be unsafe (recording / solo could change the mute of other tracks / a track isn't
// mapped into the player). Swapping in an empty render is fine — replaceTrackData recomputes
// maxLength — so deleting a track's last clip stays on the fast path.
void MainComponent::refreshPlayerTracksAfterEdit(const std::set<size_t>& affectedTracks) {
    const bool anySolo = [this] {
        for (const auto& t : tracks) if (t.solo && !t.clips.empty()) return true;
        return false;
    }();
    bool needFullRebuild = recording || anySolo;
    if (!needFullRebuild) {
        for (size_t t : affectedTracks) {
            if (t >= tracks.size() || playbackTrackMapping.find(t) == playbackTrackMapping.end()) {
                needFullRebuild = true;
                break;
            }
        }
    }
    if (needFullRebuild) {
        rebuildPlayerTracksInPlace();
        return;
    }
    // Same set of player tracks: just swap the affected tracks' audio (keeps volume/mute/position).
    for (size_t t : affectedTracks) {
        player.replaceTrackData(playbackTrackMapping[t], tracks[t].renderToBuffer());
    }
    // Same reconciliation the full rebuild does: queue wet renders for any stale clips
    // (fresh paste/duplicate copies) and HQ stretches — both background, non-blocking.
    applyAllClipEffectsToPlayer();
    warmStretchesForPlayback();
}

// The clip's FULL base take that effects render over (and trim/extend re-window from).
// Mirrors onClipResize's extension-source choice: the converted instrument audio when the
// clip is showing its converted state, otherwise the raw original recording, otherwise the
// clip's own data (no original to extend into). data is always a window into this.
bool MainComponent::clipConvertedAudioActiveForTrack(const AudioClip& clip, size_t trackIndex) const {
    return trackIndex < tracks.size()
        && AudioClip::convertedAudioActive(clip, tracks[trackIndex].instrumentName);
}

const std::vector<float>& MainComponent::clipExtendableSource(const AudioClip& clip, size_t trackIndex) const {
    // Use the converted take (instrument render OR autotuned voice) when it's the
    // active one for this track, otherwise the raw original recording. Without the
    // autotune-on-Voice handling, an autotuned clip would fall back to raw voice here
    // and FX/extend would build on the raw voice, masking the per-note edits.
    if (trackIndex < tracks.size())
        return AudioClip::extendableSource(clip, tracks[trackIndex].instrumentName);
    return clip.hasOriginalState() ? clip.originalData : clip.data;
}

void MainComponent::rebuildPlayerEffects(size_t trackIndex, int clipIndex) {
    // A clip's effects changed. Kick a background pedalboard render; when it
    // finishes, effectProcessor->onJobComplete stores the stereo wet and refreshes
    // playback. Meanwhile refresh now so a *removal* reverts to dry immediately
    // (and the clip plays dry until the fresh wet render lands). Refresh only the
    // affected track (lightweight) rather than rebuilding the whole player.
    requestClipEffectRender(trackIndex, clipIndex);
    if (playing || recording) {
        refreshPlayerTrackInPlace(trackIndex);
    }
    // Repaint the clip's waveform so removing an effect reverts it to the dry
    // shape immediately (clearFx emptied fxDisplay); an edit shows the new wet
    // shape once its background render lands (see effectProcessor->onJobComplete).
    if (trackIndex < trackLanes.size() && trackLanes[trackIndex]) {
        if (auto* w = trackLanes[trackIndex]->getWaveformComponent()) w->repaint();
    }
}

void MainComponent::applyAllClipEffectsToPlayer() {
    // Ensure every clip with active effects has an up-to-date stereo wet render.
    // Newly loaded / changed clips get queued; already-current ones are skipped.
    // Called after (re)building player tracks so effects survive load + edits.
    for (size_t t = 0; t < tracks.size(); ++t) {
        for (int c = 0; c < static_cast<int>(tracks[t].clips.size()); ++c) {
            requestClipEffectRender(t, c);
        }
    }
}

// Rebuild every player track buffer from the current clip state so volume-envelope
// edits become audible on the next playback. Delegates to the in-place rebuild so a
// caller during playback can never reset the position or drop per-track volume/mute.
void MainComponent::rebuildPlayerTracks() {
    rebuildPlayerTracksInPlace();
}
