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

void MainComponent::onTrackVolumeChange(size_t trackIndex, float volume) {
    // Update player volume in real-time during playback
    if (playing) {
        auto it = playbackTrackMapping.find(trackIndex);
        if (it != playbackTrackMapping.end()) {
            player.setTrackVolume(it->second, volume);
        }
    }

    // Drive waveform visual amplitude from track volume
    if (trackIndex < trackLanes.size() && trackLanes[trackIndex]) {
        if (auto* waveform = trackLanes[trackIndex]->getWaveformComponent()) {
            waveform->setTrackVolume(volume);
        }
    }
}

void MainComponent::onTrackMuteChange(size_t trackIndex, bool muted) {
    // Update player mute state in real-time during playback
    if (playing) {
        // Recalculate mute states based on solo/mute for all tracks
        bool anySolo = false;
        for (const auto& track : tracks) {
            if (track.solo && !track.clips.empty()) {
                anySolo = true;
                break;
            }
        }
        
        // Update mute state for all mapped tracks
        for (const auto& mapping : playbackTrackMapping) {
            size_t uiIndex = mapping.first;
            size_t playerIndex = mapping.second;
            
            const auto& track = tracks[uiIndex];
            bool shouldMute = false;
            if (anySolo) {
                shouldMute = !track.solo || track.muted;
            } else {
                shouldMute = track.muted;
            }
            
            player.setTrackMuted(playerIndex, shouldMute);
        }
    }
}

void MainComponent::onInstrumentChange(size_t trackIndex, const std::string& instrument) {
    if (trackIndex >= tracks.size()) return;

    saveUndoState("Change instrument");
    tracks[trackIndex].instrumentName = instrument;

    // Update the in-clip instrument label on this lane
    if (trackIndex < trackLanes.size() && trackLanes[trackIndex]) {
        if (auto* wf = trackLanes[trackIndex]->getWaveformComponent()) {
            wf->setInstrumentName(instrument);
        }
    }

    if (instrument == "Voice") {
        // Revert all clips to original voice audio. Preserve each clip's
        // instrumentData / convertedInstrument so switching back to that
        // instrument is a cache hit (no Python run, no spinner).
        instrumentProcessor->cancelJobsForTrack(trackIndex);
        std::vector<size_t> keyedClips;
        std::vector<size_t> editedClips;
        for (size_t ci = 0; ci < tracks[trackIndex].clips.size(); ++ci) {
            auto& clip = tracks[trackIndex].clips[ci];
            if (clip.isFxClip) continue;  // FX clips stay as the FX — never reverted/converted
            // Keep the trim window so reverting the track to Voice doesn't
            // re-expand chopped clips.
            clip.resourceDataKeepingTrim(clip.originalData);
            clip.instrumentProcessingState = AudioClip::InstrumentProcessingState::None;
            // A clip with a key autotunes to it even on a Voice track (the key is a
            // per-clip property); a clip with note edits (no key) renders those as
            // autotuned voice — both so the processed sound survives, not just shows.
            const int effKeyRoot = (clip.clipKeyRoot == -2) ? projectKeyRoot : clip.clipKeyRoot;
            if (effKeyRoot >= 0)              keyedClips.push_back(ci);
            else if (clip.hasNoteOverrides()) editedClips.push_back(ci);
        }
        // Autotune keyed clips / render edited notes (re-applied via onJobComplete). Done
        // after the revert loop so the player rebuild below plays the raw voice until the
        // async render lands.
        for (size_t ci : keyedClips)  processClipForInstrument(trackIndex, ci);
        for (size_t ci : editedClips) queueNoteEditRender(trackIndex, ci);

        // Rebuild player immediately
        if (playing || recording) {
            refreshPlayerTracksAfterEdit({trackIndex});
        } else {
            player.clearTracks();
            playbackTrackMapping.clear();
            for (size_t i = 0; i < tracks.size(); i++) {
                auto rendered = tracks[i].renderToBuffer();
                if (!rendered.empty()) {
                    size_t playerTrackIndex = player.addTrack(rendered);
                    playbackTrackMapping[i] = playerTrackIndex;
                }
            }
        }
        // Preserve the viewport scroll across the lane rebuild: updateTrackLanes()
        // otherwise lets the container resize snap the horizontal scroll back to the
        // left. Same save/restore the async conversion path uses in onJobComplete.
        const int savedScrollX = trackViewport.getViewPositionX();
        const int savedScrollY = trackViewport.getViewPositionY();
        updateTrackLanes();
        trackViewport.setViewPosition(savedScrollX, savedScrollY);
        controlsViewport.setViewPosition(0, savedScrollY);

        statusLabel->setText("Track " + juce::String(trackIndex + 1) + ": Voice (original)",
                            juce::dontSendNotification);
        statusLabel->setColour(juce::Label::textColourId, getAccentColor());
    } else {
        // Process all clips through new instrument
        instrumentProcessor->cancelJobsForTrack(trackIndex);
        for (size_t i = 0; i < tracks[trackIndex].clips.size(); i++) {
            if (tracks[trackIndex].clips[i].isFxClip) continue;  // FX clips never convert
            processClipForInstrument(trackIndex, i);
        }

        statusLabel->setText("Processing Track " + juce::String(trackIndex + 1) + ": " + juce::String(instrument) + "...",
                            juce::dontSendNotification);
        statusLabel->setColour(juce::Label::textColourId, getAccentColor());
    }

    // Show/hide the overlay based on whether any clip is now queued for conversion.
    refreshTrackOverlay(trackIndex);
}

void MainComponent::processClipForInstrument(size_t trackIndex, size_t clipIndex) {
    if (trackIndex >= tracks.size() || clipIndex >= tracks[trackIndex].clips.size()) return;

    auto& clip = tracks[trackIndex].clips[clipIndex];
    if (clip.data.empty() && clip.originalData.empty()) return; // Skip empty clips

    // FX clips are samples (riser/impact/sweep), not voice to translate — never run
    // them through voice-to-instrument conversion (it would overwrite their audio).
    // Their "Key" change is handled as a transpose via applyFxClipTranspose instead.
    if (clip.isFxClip) return;

    // Ensure the clip has a stable id - any clip born without one (older code
    // path or older session-state load) gets one here so its conversion result
    // can find its way home.
    if (clip.clipId == 0) clip.clipId = makeClipId();

    const std::string& targetInstrument = tracks[trackIndex].instrumentName;

    // Effective key for THIS clip: explicit per-clip key (effects menu) overrides
    // the project key; otherwise the clip inherits the project key (clipKeyRoot==-2).
    const int    effKeyRoot = (clip.clipKeyRoot == -2) ? projectKeyRoot : clip.clipKeyRoot;
    const juce::String effScale = (clip.clipKeyRoot == -2) ? projectScale : clip.clipScale;

    // Voice track: there's no instrument to convert to, but a chosen key still
    // means "auto-tune the raw voice to that key" (pseudo-instrument "autotune").
    // No key (None) => plain voice.
    if (targetInstrument == "Voice") {
        if (effKeyRoot < 0) {
            // No key — revert to the pristine voice and drop any autotune cache.
            // Keep the trim window so reverting doesn't re-expand a chopped clip.
            instrumentProcessor->cancelJobsForClip(clip.clipId);
            clip.resourceDataKeepingTrim(clip.originalData);
            clip.instrumentData.clear();
            clip.convertedInstrument.clear();
            clip.convertedKeyRoot = -1;
            clip.instrumentProcessingState = AudioClip::InstrumentProcessingState::None;
            // The dry audio just changed back to the pristine voice — re-bake the
            // normalize (if requested) and re-render the FX chain on top so they
            // survive the key change (their async callbacks refresh playback/visuals).
            reapplyClipNormalizeAndEffects(trackIndex, static_cast<int>(clipIndex));
            refreshTrackOverlay(trackIndex);
            return;
        }
        // Key set: reuse cached autotune if it matches, else run it.
        const bool cached = clip.convertedInstrument == "autotune"
            && clip.convertedKeyRoot == effKeyRoot && clip.convertedScale == effScale
            && !clip.instrumentData.empty()
            && clip.instrumentProcessingState == AudioClip::InstrumentProcessingState::Done;
        if (cached) {
            instrumentProcessor->cancelJobsForClip(clip.clipId);
            clip.resourceDataKeepingTrim(clip.instrumentData);
            clip.instrumentProcessingState = AudioClip::InstrumentProcessingState::Done;
            // A cached-key swap also drops the loudness bake / FX wet (both live on
            // clip.data) — re-bake normalize (if requested) then re-render effects.
            reapplyClipNormalizeAndEffects(trackIndex, static_cast<int>(clipIndex));
            refreshTrackOverlay(trackIndex);
            return;
        }
        instrumentProcessor->cancelJobsForClip(clip.clipId);
        VoiceToInstrumentProcessor::Job atJob;
        atJob.clipId = clip.clipId;
        atJob.trackIndex = trackIndex;
        atJob.instrument = "autotune";   // pseudo-instrument: pitch-correct the voice
        atJob.voiceData = clip.originalData.empty() ? clip.data : clip.originalData;
        atJob.keyRoot = effKeyRoot;
        atJob.scale = effScale.toStdString();
        clip.instrumentProcessingState = AudioClip::InstrumentProcessingState::Queued;
        instrumentProcessor->queueJob(std::move(atJob));
        refreshTrackOverlay(trackIndex);
        return;
    }

    // Already converted for this instrument - reuse the cached instrumentData
    // instead of paying for another Python run. Promotes the cache to clip.data
    // so the player picks it up immediately.
    if (!clipNeedsConversion(trackIndex, clip)) {
        instrumentProcessor->cancelJobsForClip(clip.clipId);
        clip.resourceDataKeepingTrim(clip.instrumentData);
        clip.instrumentProcessingState = AudioClip::InstrumentProcessingState::Done;
        // A cached-key swap also drops the loudness bake / FX wet (both live on
        // clip.data) — re-bake normalize (if requested) then re-render effects.
        reapplyClipNormalizeAndEffects(trackIndex, static_cast<int>(clipIndex));
        refreshTrackOverlay(trackIndex);
        return;
    }

    // Cancel any in-queue job for this clip - the old job is now stale (e.g.
    // user switched instruments rapidly, or this is being re-queued after a
    // cross-track move). The in-flight subprocess (if running) will drop its
    // result via the stale-instrument guard in onJobComplete.
    instrumentProcessor->cancelJobsForClip(clip.clipId);

    // Use originalData (voice recording) as input, fall back to data
    const auto& voiceData = clip.originalData.empty() ? clip.data : clip.originalData;

    VoiceToInstrumentProcessor::Job job;
    job.clipId = clip.clipId;
    job.trackIndex = trackIndex;
    job.instrument = targetInstrument;
    job.voiceData = voiceData;  // Copy
    // Effective auto-tune key for THIS clip (computed above): an explicit per-clip
    // key overrides the project key; otherwise the clip inherits the project key.
    // The project key only affects clips at their first conversion; existing clips
    // are never re-tuned by a later project change.
    job.keyRoot = effKeyRoot;
    job.scale = effScale.toStdString();

    clip.instrumentProcessingState = AudioClip::InstrumentProcessingState::Queued;
    instrumentProcessor->queueJob(std::move(job));

    // Bake this instrument's note-audition bank IN PARALLEL with the conversion (dedicated
    // worker + own Python process). By the time the conversion lands and the user can open
    // "Notes", every audition note is already on disk — the editor plays the real sfizz+FX
    // note from the first millisecond. Permanent: later sessions skip straight to disk reads.
    ensureNoteBankForClip(trackIndex, static_cast<int>(clipIndex), /*loadIntoMemory*/ false);

    // Surface the overlay immediately so the user sees feedback on auto-convert
    // (e.g., recording stop on a non-Voice track) as well as bulk conversions.
    refreshTrackOverlay(trackIndex);
}

bool MainComponent::clipNeedsConversion(size_t trackIndex, const AudioClip& clip) const {
    if (trackIndex >= tracks.size()) return false;
    const std::string& targetInstrument = tracks[trackIndex].instrumentName;
    if (clip.originalData.empty() && clip.data.empty()) return false;
    if (targetInstrument == "Voice") {
        // Voice track: a chosen key means "autotune the voice"; None means plain
        // voice. Needs (re)work only when the desired autotune differs from cache.
        const int effRoot = (clip.clipKeyRoot == -2) ? projectKeyRoot : clip.clipKeyRoot;
        const juce::String effScale = (clip.clipKeyRoot == -2) ? projectScale : clip.clipScale;
        if (effRoot < 0) return false;  // no key -> plain voice, nothing to render
        const bool cached = clip.convertedInstrument == "autotune"
            && clip.convertedKeyRoot == effRoot && clip.convertedScale == effScale
            && !clip.instrumentData.empty()
            && clip.instrumentProcessingState == AudioClip::InstrumentProcessingState::Done;
        return !cached;
    }
    // An explicit per-clip key that differs from what the cache was built with
    // forces a re-conversion (the user changed this clip's key). Inherit clips
    // (clipKeyRoot == -2) are NOT re-converted when the project key changes later.
    const bool keyChanged = clip.clipKeyRoot != -2
        && (clip.clipKeyRoot != clip.convertedKeyRoot || clip.clipScale != clip.convertedScale);
    // Cache hit: clip already holds finished output for this exact instrument + key.
    if (!keyChanged
        && clip.convertedInstrument == targetInstrument
        && !clip.instrumentData.empty()
        && clip.instrumentProcessingState == AudioClip::InstrumentProcessingState::Done) {
        return false;
    }
    return true;
}

bool MainComponent::trackIsConverting(size_t trackIndex) const {
    if (trackIndex >= tracks.size()) return false;
    for (const auto& clip : tracks[trackIndex].clips) {
        const auto s = clip.instrumentProcessingState;
        if (s == AudioClip::InstrumentProcessingState::Queued ||
            s == AudioClip::InstrumentProcessingState::Processing) {
            return true;
        }
    }
    return false;
}

void MainComponent::refreshTrackOverlay(size_t trackIndex) {
    if (trackIndex >= tracks.size()) return;
    if (trackIndex >= trackControlPanels.size() || !trackControlPanels[trackIndex]) return;
    bool active = trackIsConverting(trackIndex);
    trackControlPanels[trackIndex]->setConverting(
        active, juce::String(tracks[trackIndex].instrumentName));
}

void MainComponent::updateTrackOverlayBounds() {
    // No-op: the converting indicator now lives inside each TrackControlPanel,
    // which is already positioned by updateTrackLanes(), so no separate bounds
    // management is needed. Kept for callers that still invoke it on scroll/resize.
}

void MainComponent::onSplitAtPlayhead(size_t trackIndex) {
    if (trackIndex >= tracks.size()) return;

    auto& clips = tracks[trackIndex].clips;
    if (clips.empty()) return;
    
    // Save undo state before splitting
    saveUndoState("Split clip");
    
    int splitPoint = playheadPosition;
    std::vector<AudioClip> newClips;
    std::vector<uint64_t> splitHalfIds;  // halves to re-validate (wet FX, stretch, normalize)

    for (auto& clip : clips) {
        int clipStart = clip.startPosition;
        int clipEnd = clip.getEndPosition();
        
        // Check if playhead is within this clip
        if (splitPoint > clipStart && splitPoint < clipEnd) {
            // Split this clip into two. splitOffset is a timeline (render) offset; the
            // base-`data` cut is splitOffset * speed (no-op at speed 1.0). Both halves
            // inherit the parent's playbackSpeed so their widths/pitch stay consistent.
            int splitOffset = splitPoint - clipStart;
            int splitOffsetBase = std::clamp(
                static_cast<int>(std::lround(splitOffset * static_cast<double>(clip.playbackSpeed))),
                0, static_cast<int>(clip.data.size()));

            // Build each half through makeClipFragment so it inherits the FULL clip instead of
            // being reset: the volume envelope (and effects/fades/name) carry over and
            // dataSrcOffset advances correctly. The envelope is stored in the original-audio
            // domain, so each half shows its own window of the same curve and the cut frame
            // reads the same gain on both sides (e.g. 50% -> 50% / 50%).
            const int dataLen = static_cast<int>(clip.data.size());

            // Left half: window [0, splitOffsetBase) of the parent.
            AudioClip leftClip = makeClipFragment(clip, 0, splitOffsetBase, clipStart);
            leftClip.deepCopyEffects();  // independent effect objects (makeClipFragment shares shared_ptrs)
            if (!leftClip.data.empty()) {
                splitHalfIds.push_back(leftClip.clipId);
                newClips.push_back(leftClip);
            }

            // Right half: window [splitOffsetBase, end); dataSrcOffset advances inside makeClipFragment.
            AudioClip rightClip = makeClipFragment(clip, splitOffsetBase, dataLen - splitOffsetBase, splitPoint);
            rightClip.color = customAccentColor.brighter(0.1f); // keep the existing right-half color cue
            rightClip.deepCopyEffects();
            if (!rightClip.data.empty()) {
                splitHalfIds.push_back(rightClip.clipId);
                newClips.push_back(rightClip);
            }
        } else {
            // Clip doesn't span the split point - keep as is
            newClips.push_back(clip);
        }
    }
    
    clips = std::move(newClips);

    // Re-validate the freshly-sliced halves' data-keyed caches: wet FX, HQ time-stretch
    // (tempo), and the normalize bake all live on/are keyed to clip.data, which the slice
    // changed. reapplyClipPostProcessing re-renders them (async; audible on Play shortly
    // after, per the offline-FX model). Without this the halves play DRY even though the
    // effect chain copied over. Each half also got independent effect objects above.
    for (uint64_t id : splitHalfIds) {
        for (size_t c = 0; c < clips.size(); ++c) {
            if (clips[c].clipId == id) {
                reapplyClipPostProcessing(trackIndex, static_cast<int>(c));
                break;
            }
        }
    }

    // Update waveform display
    if (trackIndex < trackLanes.size()) {
        if (auto* waveform = trackLanes[trackIndex]->getWaveformComponent()) {
            waveform->repaint();
        }
    }
    
    // Update control panel
    if (trackIndex < trackControlPanels.size()) {
        trackControlPanels[trackIndex]->repaint();
    }
    
    // Rebuild player tracks
    if (playing || recording) {
        refreshPlayerTracksAfterEdit({trackIndex});
    } else {
        player.clearTracks();
        for (const auto& track : tracks) {
            auto rendered = track.renderToBuffer();
            if (!rendered.empty()) {
                player.addTrack(rendered);
            }
        }
    }

    statusLabel->setText("Split clip at playhead", juce::dontSendNotification);
    statusLabel->setColour(juce::Label::textColourId, getAccentColor());
}
