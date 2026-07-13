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

// ============ Clip Context Menu ============

void MainComponent::showClipContextMenu(size_t trackIndex, int clipIndex, juce::Point<int> screenPos) {
    if (trackIndex >= tracks.size() || clipIndex < 0 ||
        clipIndex >= static_cast<int>(tracks[trackIndex].clips.size())) {
        return;
    }

    const auto& clip = tracks[trackIndex].clips[clipIndex];

    // Apply a Settings-panel-style popup look (10px radius, dim border, neutral
    // row hover) so the right-click menu feels like the other slide-out panels
    // instead of a combo dropdown.
    if (!clipContextMenuLookAndFeel) {
        clipContextMenuLookAndFeel = std::make_unique<DAWContextMenuLookAndFeel>();
    }

    juce::PopupMenu menu;
    menu.setLookAndFeel(clipContextMenuLookAndFeel.get());

    // Tempo: opens the tempo panel (a styled BPM slider). The slider is the only way to
    // change a clip's tempo — no presets — and it resizes the clip on release, not live.
    menu.addItem(7, "Tempo");

    menu.addItem(6, "Effects");

    // Volume envelope (crescendo/decrescendo): a single item opens the focused, modal
    // on-clip volume editor (toggles off if already editing this clip). Clearing now lives
    // on a "Clear" chip inside the editor (see ClipResetBar), not in this menu.
    const bool inEnvelopeEdit = isClipInEnvelopeEdit(trackIndex, clipIndex);
    menu.addItem(8, inEnvelopeEdit ? "Stop Editing Volume Envelope" : "Volume Envelope");

    // Fade in / out: a single item opens the focused, modal on-clip fade editor (two corner
    // handles). Clearing now lives on a "Clear" chip inside the editor (see ClipResetBar).
    const bool inFadeEdit = isClipInFadeEdit(trackIndex, clipIndex);
    menu.addItem(13, inFadeEdit ? "Stop Editing Fades" : "Fade In / Out");

    // Per-note pitch editor: opens the focused, modal inline piano-roll for this clip
    // (toggles off if already editing it). Not offered on FX clips (atonal samples).
    if (!clip.isFxClip) {
        const bool inNoteEdit = isClipInNoteEdit(trackIndex, clipIndex);
        menu.addItem(12, inNoteEdit ? "Stop Editing Notes" : "Notes");
        // Right-clicking a note-editable clip is the last-second "about to edit" signal: pull the
        // audition bank into memory now (disk-cache read, or a bake for a cold cache) so opening
        // "Notes" auditions the exact FX-included note instantly. Covers project-loaded clips
        // never converted this session.
        if (!inNoteEdit && !isNoteEditing())
            ensureNoteBankForClip(trackIndex, clipIndex);
    }

    menu.addSeparator();
    menu.addItem(5, "Delete Clip");

    menu.showMenuAsync(juce::PopupMenu::Options()
        .withTargetScreenArea(juce::Rectangle<int>(screenPos.x, screenPos.y, 1, 1)),
        [this, trackIndex, clipIndex, screenPos](int result) {
            switch (result) {
                case 5: onDeleteClip(trackIndex, clipIndex); break;
                case 6: {
                    showFLStudioEffectsDialog(trackIndex, clipIndex, screenPos);
                    break;
                }
                case 7: showClipTempoPanel(trackIndex, clipIndex, screenPos); break;
                case 8: toggleEnvelopeEditMode(trackIndex, clipIndex); break;
                case 12: toggleNoteEditMode(trackIndex, clipIndex); break;
                case 13: toggleFadeEditMode(trackIndex, clipIndex); break;
            }
        });
}

void MainComponent::showFLStudioEffectsDialog(size_t trackIndex, int clipIndex, juce::Point<int> screenPos) {
    if (trackIndex >= tracks.size() || clipIndex < 0 ||
        clipIndex >= static_cast<int>(tracks[trackIndex].clips.size())) {
        return;
    }

    toggleEffectsPanel(trackIndex, clipIndex, screenPos);
}

// Set a clip's tempo (BPM-based time-stretch, pitch preserved). playbackSpeed is derived
// as clipTempo/baseTempo; the translation pipeline is untouched (it ingests originalData).
// Lower BPM -> wider/longer/slower, higher BPM -> narrower/shorter/faster.
void MainComponent::setClipTempo(size_t trackIndex, int clipIndex, float newTempo, bool pushUndo) {
    if (trackIndex >= tracks.size() || clipIndex < 0 ||
        clipIndex >= static_cast<int>(tracks[trackIndex].clips.size())) {
        return;
    }

    auto& clip = tracks[trackIndex].clips[clipIndex];
    // Clamp to the supported stretch range (0.25x..4x), expressed in BPM around the base.
    newTempo = juce::jlimit(clip.baseTempo * 0.25f, clip.baseTempo * 4.0f, newTempo);
    if (std::abs(clip.clipTempo - newTempo) < 0.05f) return;  // no change

    if (pushUndo) saveUndoState("Change clip tempo");

    clip.clipTempo = newTempo;
    clip.applyTempoToSpeed();
    clip.invalidateSpeedBuffer();  // old buffer is for the previous speed

    // One-shot (non-drag) edit: apply the heavy tail immediately. Drag gestures instead
    // call setClipTempoLive per tick and commitClipTempo on release.
    applyClipTempoHeavy(trackIndex, clipIndex);
}

// Live drag tick: the speed change is already cheap to *show* (getRenderLength derives the
// clip width from playbackSpeed and the waveform draws from the base buffer scaled), so we
// resize + repaint on every tick for a 1:1 feel, and follow the audio live with the instant
// cheap resample (throttled). The expensive collision trim + HQ stretch run on release.
void MainComponent::setClipTempoLive(size_t trackIndex, int clipIndex, float newTempo) {
    if (trackIndex >= tracks.size() || clipIndex < 0 ||
        clipIndex >= static_cast<int>(tracks[trackIndex].clips.size())) {
        return;
    }

    auto& clip = tracks[trackIndex].clips[clipIndex];
    newTempo = juce::jlimit(clip.baseTempo * 0.25f, clip.baseTempo * 4.0f, newTempo);
    if (std::abs(clip.clipTempo - newTempo) < 0.05f) return;  // sub-BPM, nothing to redraw

    clip.clipTempo = newTempo;
    clip.applyTempoToSpeed();
    clip.invalidateSpeedBuffer();

    // Resize the clip 1:1 with the slider — O(1), no time-stretch on this thread. No
    // collision trimming during the drag (the clip may visually overlap a neighbor; that
    // resolves on release), so this stays fully non-destructive and cheap.
    updateTrackContainerSize();
    if (trackIndex < trackLanes.size() && trackLanes[trackIndex]) {
        if (auto* waveform = trackLanes[trackIndex]->getWaveformComponent()) {
            waveform->repaint();
        }
        trackLanes[trackIndex]->repaint();
    }

    // If playing, morph the audio live using the cheap (instant) linear resample, throttled
    // to ~30 Hz so the 60 Hz drag cadence doesn't churn full-track re-renders and glitch
    // playback. The HQ pitch-preserving stretch replaces it on release (commitClipTempo).
    if (playing || recording) {
        const juce::uint32 now = juce::Time::getMillisecondCounter();
        if (now - lastTempoAudioSwapMs >= 33) {
            lastTempoAudioSwapMs = now;
            clip.ensureSpeedBuffer();
            refreshPlayerTrackInPlace(trackIndex);
        }
    }

    if (statusLabel) {
        statusLabel->setText("Clip tempo: " + juce::String(juce::roundToInt(clip.clipTempo)) + " BPM ("
                                 + juce::String(clip.playbackSpeed, 2) + "x)",
                             juce::dontSendNotification);
        statusLabel->setColour(juce::Label::textColourId, getAccentColor());
    }
}

// Release end of a live tempo drag. The final speed was already applied per-tick by
// setClipTempoLive, so we deliberately skip setClipTempo's tempo-equality guard and run the
// heavy tail directly. Undo was captured once at drag start.
void MainComponent::commitClipTempo(size_t trackIndex, int clipIndex) {
    if (trackIndex >= tracks.size() || clipIndex < 0 ||
        clipIndex >= static_cast<int>(tracks[trackIndex].clips.size())) {
        return;
    }
    applyClipTempoHeavy(trackIndex, clipIndex);
}

// Raise the live-dragged clip so its waveform draws on top of its right neighbor while a
// tempo drag grows it over them (the live path skips collision trimming, so they overlap
// until release). Clears every other lane so only the drag target is ever raised; pass
// clipIndex = -1 to clear all.
void MainComponent::setTempoRaiseClip(size_t trackIndex, int clipIndex) {
    for (size_t i = 0; i < trackLanes.size(); ++i) {
        if (!trackLanes[i]) continue;
        if (auto* wf = trackLanes[i]->getWaveformComponent())
            wf->setTempoRaiseClipIndex((i == trackIndex && clipIndex >= 0) ? clipIndex : -1);
    }
}

// Heavy tail shared by setClipTempo (one-shot edits) and commitClipTempo (drag release):
// collision-trim neighbors, relayout/repaint, kick the HQ stretch, swap the player. Assumes
// the clip's clipTempo/playbackSpeed are already applied and its speed buffer invalidated.
void MainComponent::applyClipTempoHeavy(size_t trackIndex, int clipIndex) {
    if (trackIndex >= tracks.size() || clipIndex < 0 ||
        clipIndex >= static_cast<int>(tracks[trackIndex].clips.size())) {
        return;
    }

    auto& clip = tracks[trackIndex].clips[clipIndex];

    // The stretched clip carves its on-track neighbors exactly like a dragged clip does, so
    // slowing a clip (which lengthens it) never leaves clips overlapping/stacked. Protect the
    // changed clip so handleClipCollisions trims its neighbors but never the clip itself.
    const uint64_t changedId = clip.clipId;
    {
        AudioClip footprint = clip;  // copy: handleClipCollisions may reallocate the clips vector
        std::set<uint64_t> protectedIds{ changedId };
        handleClipCollisions(trackIndex, footprint, &protectedIds);
        std::sort(tracks[trackIndex].clips.begin(), tracks[trackIndex].clips.end(),
                  [](const AudioClip& a, const AudioClip& b) { return a.startPosition < b.startPosition; });
        // Neighbors may have been trimmed/split/deleted, shifting indices — re-find the changed clip.
        size_t t; int idx;
        if (findClipById(changedId, t, idx)) { trackIndex = t; clipIndex = idx; }
    }
    // The `clip` reference above may now be dangling (vector reallocation) — re-acquire it.
    auto& changed = tracks[trackIndex].clips[clipIndex];

    // Visual update only — all O(1) (getRenderLength is computed directly and the waveform
    // draws from the base buffer scaled), so the clip resizes instantly. No time-stretch on
    // this thread.
    updateTrackContainerSize();

    if (trackIndex < trackLanes.size() && trackLanes[trackIndex]) {
        if (auto* waveform = trackLanes[trackIndex]->getWaveformComponent()) {
            waveform->repaint();
        }
        trackLanes[trackIndex]->repaint();
    }

    // Kick the high-quality pitch-preserving stretch on a background thread (also pre-warms
    // for the next play when stopped). It swaps in seamlessly via applyStretchResult.
    requestClipStretch(trackIndex, clipIndex);

    // If already playing, make the new tempo audible immediately using the cheap (instant)
    // buffer, swapped in place so playback never stops — HQ replaces it shortly. No
    // full-project rebuild / clearTracks (which would reset position and cause a gap).
    if (playing || recording) {
        changed.ensureSpeedBuffer();          // cheap linear resample (fast)
        refreshPlayerTrackInPlace(trackIndex);
    }

    if (statusLabel) {
        statusLabel->setText("Clip tempo: " + juce::String(juce::roundToInt(changed.clipTempo)) + " BPM ("
                                 + juce::String(changed.playbackSpeed, 2) + "x)",
                             juce::dontSendNotification);
        statusLabel->setColour(juce::Label::textColourId, getAccentColor());
    }
}

// Enqueue a background HQ (pitch-preserving) stretch for a clip. The worker reads only a
// captured copy of the clip's data (race-free) and posts the result back to the message
// thread. A per-clip generation token lets stale results be discarded.
void MainComponent::requestClipStretch(size_t trackIndex, int clipIndex) {
    if (trackIndex >= tracks.size() || clipIndex < 0 ||
        clipIndex >= static_cast<int>(tracks[trackIndex].clips.size())) {
        return;
    }
    auto& clip = tracks[trackIndex].clips[clipIndex];
    if (clip.isSpeedNormal() || clip.data.empty()) return;        // no stretch needed
    if (clip.isSpeedBufferHQCurrent()) return;                    // HQ already current

    const uint64_t generation = ++clip.stretchGeneration;
    const uint64_t clipId = clip.clipId;
    const float speed = clip.playbackSpeed;
    const int baseLen = static_cast<int>(clip.data.size());
    std::vector<float> input = clip.data;                          // copy for the worker
    juce::Component::SafePointer<MainComponent> safeThis(this);

    stretchPool.addJob([safeThis, clipId, generation, baseLen, speed,
                        input = std::move(input)]() mutable {
        std::vector<float> hq = timeStretchPreservePitch(input, speed);
        juce::MessageManager::callAsync(
            [safeThis, clipId, generation, baseLen, speed, hq = std::move(hq)]() mutable {
                if (auto* self = safeThis.getComponent()) {
                    self->applyStretchResult(clipId, generation, baseLen, speed, std::move(hq));
                }
            });
    });
}

// Message-thread apply of a finished HQ stretch. Locates the clip by stable clipId and
// only applies if it's still the current request (generation + data length + speed match).
void MainComponent::applyStretchResult(uint64_t clipId, uint64_t generation, int baseLen,
                                       float speed, std::vector<float> hq) {
    for (size_t t = 0; t < tracks.size(); ++t) {
        for (size_t ci = 0; ci < tracks[t].clips.size(); ++ci) {
            auto& clip = tracks[t].clips[ci];
            if (clip.clipId != clipId) continue;
            const bool current = clip.stretchGeneration == generation
                && static_cast<int>(clip.data.size()) == baseLen
                && std::abs(clip.playbackSpeed - speed) < 1e-6f;
            if (!current || hq.empty()) return;  // stale / edited / deleted-replaced
            juce::Logger::writeToLog("[FXDiag] stretchLanded clip=" + juce::String((juce::int64)clipId) +
                " baseLen=" + juce::String(baseLen));
            clip.speedData = std::move(hq);
            clip.speedCacheBaseLen = baseLen;
            clip.speedCacheSpeed = speed;
            clip.speedCacheDataFP = clip.dataFingerprint();
            clip.speedIsHQ = true;
            // Effects render on the post-stretch buffer, so the wet rendered on the cheap
            // pre-warm buffer is now stale (fxKey folds in speedIsHQ). Re-render it on the
            // HQ stretch so the played/drawn effects sit on the final audio. No-op when the
            // clip has no active effects. onJobComplete repaints + hot-swaps when it lands.
            requestClipEffectRender(t, static_cast<int>(ci));
            // Seamlessly upgrade the playing audio for this track (no position reset).
            if (playing || recording) refreshPlayerTrackInPlace(t);
            return;
        }
    }
}

// Re-render a single track and swap its buffer into the player in place (preserving
// playback position). Falls back to a full rebuild if the track isn't mapped yet.
void MainComponent::refreshPlayerTrackInPlace(size_t trackIndex) {
    if (trackIndex >= tracks.size()) return;
    auto it = playbackTrackMapping.find(trackIndex);
    if (it == playbackTrackMapping.end()) {
        rebuildPlayerTracksInPlace();
        return;
    }
    auto rendered = tracks[trackIndex].renderToBuffer();
    player.replaceTrackData(it->second, std::move(rendered));
}

// Bounded live-preview audio swap: instead of re-rendering the whole edited track
// every ~30 Hz (O(all clips on the track)), cache the track rendered WITHOUT the
// edited clip once per gesture, then per swap copy that base and re-mix only the
// edited clip on top (O(edited clip)). Keeps playback editing fast on tracks with
// many clips. The base is invalidated on every event that could change the other
// clips (see invalidatePreviewBaseMix call sites), so it can't go stale.
void MainComponent::refreshEditedTrackPreviewAudio(size_t trackIndex, uint64_t editedClipId,
                                                   int editedClipIdx) {
    if (trackIndex >= tracks.size()) return;
    auto it = playbackTrackMapping.find(trackIndex);
    if (it == playbackTrackMapping.end()) { rebuildPlayerTracksInPlace(); return; }
    auto& track = tracks[trackIndex];
    if (editedClipIdx < 0 || editedClipIdx >= static_cast<int>(track.clips.size())) {
        refreshPlayerTrackInPlace(trackIndex);
        return;
    }
    const int totalLength = track.getTotalLength();

    // (Re)build the base mix (all clips except the edited one) when stale.
    if (!previewBaseValid || previewBaseTrackIdx != trackIndex || previewBaseClipId != editedClipId
        || static_cast<int>(previewBaseMix.size()) != totalLength) {
        previewBaseMix = track.renderToBufferExcluding(editedClipId);
        previewBaseTrackIdx = trackIndex;
        previewBaseClipId = editedClipId;
        previewBaseValid = true;
    }

    // base + edited clip -> player. The copy is O(track) (memory-bound); the saved
    // work is re-evaluating every other clip's envelope/volume each swap.
    StereoBuffer mixed = previewBaseMix;
    track.mixClipInto(mixed, track.clips[editedClipIdx], totalLength);
    player.replaceTrackData(it->second, std::move(mixed));
}

// Kick HQ stretches for every speed!=1 clip that doesn't already have a current HQ buffer
// (e.g. after load/edit). Playback starts instantly on the cheap buffer and upgrades to HQ
// as each job finishes. Called after (re)building player tracks for playback.
void MainComponent::warmStretchesForPlayback() {
    for (size_t t = 0; t < tracks.size(); ++t) {
        for (size_t c = 0; c < tracks[t].clips.size(); ++c) {
            auto& clip = tracks[t].clips[c];
            if (!clip.isSpeedNormal() && !clip.data.empty() && !clip.isSpeedBufferHQCurrent()) {
                requestClipStretch(t, static_cast<int>(c));
            }
        }
    }
}
