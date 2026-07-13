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

void MainComponent::onPasteClip() {
    // MULTI-CLIP PASTE: drop the whole copied group at the playhead, preserving relative
    // spacing and track layout. The group's anchor (earliest/topmost clip) lands at the
    // playhead on the currently selected track.
    if (!clipboardClips.empty()) {
        if (selectedTrackIndex < 0 || selectedTrackIndex >= static_cast<int>(tracks.size())) {
            statusLabel->setText("No track selected", juce::dontSendNotification);
            statusLabel->setColour(juce::Label::textColourId, DAWColors::textDim);
            return;
        }
        const int keepScrollX = trackViewport.getViewPositionX();
        const int keepScrollY = trackViewport.getViewPositionY();
        const int maxTrackIdx = static_cast<int>(tracks.size()) - 1;

        saveUndoState("Paste clips");

        // Pass 1: mint the new clips (positions + fresh ids), collect the protected id set.
        struct Placed { AudioClip clip; size_t track; };
        std::vector<Placed> placed;
        std::set<uint64_t> newIds;
        for (const auto& entry : clipboardClips) {
            // Only paste into tracks that actually exist below the paste point. If the
            // group was copied across more tracks than are available now, drop the
            // overflow (keep the top N) instead of collapsing them onto the last track.
            int dest = selectedTrackIndex + entry.trackOffset;
            if (dest < 0 || dest > maxTrackIdx) continue;
            size_t targetTrack = static_cast<size_t>(dest);
            AudioClip nc = entry.clip;
            nc.clipId = makeClipId();
            nc.audioFileId.clear();
            nc.deepCopyEffects();
            nc.startPosition = std::max(0, playheadPosition + entry.sampleOffset);
            nc.originalStartPosition = nc.startPosition;

            // Match the target track's instrument (reset to raw voice; conversion re-runs below).
            // Keep the chop window so a cut-down clip pastes cut-down, not full.
            const std::string& targetInstrument = tracks[targetTrack].instrumentName;
            nc.resourceDataKeepingTrim(nc.originalData);
            nc.instrumentData.clear();
            nc.convertedInstrument.clear();
            nc.instrumentProcessingState = AudioClip::InstrumentProcessingState::None;
            (void)targetInstrument;

            newIds.insert(nc.clipId);
            placed.push_back({ std::move(nc), targetTrack });
        }

        // Pass 2: place each, carving out only non-group clips (pasted clips protect each other).
        std::set<size_t> affectedTracks;
        for (auto& p : placed) {
            handleClipCollisions(p.track, p.clip, &newIds);
            tracks[p.track].clips.push_back(p.clip);
            affectedTracks.insert(p.track);
        }
        for (size_t t : affectedTracks) {
            std::sort(tracks[t].clips.begin(), tracks[t].clips.end(),
                      [](const AudioClip& a, const AudioClip& b) { return a.startPosition < b.startPosition; });
        }
        // Kick off instrument conversion for pasted clips on non-Voice tracks, then
        // re-validate each pasted clip's data-keyed caches so its effects, tempo, and
        // volume envelope carry over. For non-Voice the conversion just queued handles
        // the re-apply on completion (reapplyClipPostProcessing skips Queued clips);
        // for Voice targets this re-renders the wet FX on the reverted voice audio.
        for (uint64_t id : newIds) {
            size_t t; int idx;
            if (!findClipById(id, t, idx)) continue;
            const auto& pc = tracks[t].clips[idx];
            const int effKeyRoot = (pc.clipKeyRoot == -2) ? projectKeyRoot : pc.clipKeyRoot;
            if (tracks[t].instrumentName != "Voice" || effKeyRoot >= 0) {
                // Instrument target, or a keyed Voice target — convert/autotune (re-applies
                // per-note edits via onJobComplete).
                processClipForInstrument(t, idx);
            } else if (pc.hasNoteOverrides()) {
                // No-key Voice target with per-note edits/octave shift — render as autotuned voice.
                queueNoteEditRender(t, idx);
            }
            reapplyClipPostProcessing(t, idx);
        }

        // Select the pasted group.
        selectedClipIds = newIds;

        updateTrackContainerSize();
        updateTrackLanes();
        repaint();
        if (playheadOverlay) playheadOverlay->repaint();

        if (playing || recording) {
            refreshPlayerTracksAfterEdit(affectedTracks);
        } else {
            player.clearTracks();
            for (const auto& track : tracks) {
                auto rendered = track.renderToBuffer();
                if (!rendered.empty()) player.addTrack(rendered);
            }
        }

        trackViewport.setViewPosition(keepScrollX, keepScrollY);
        controlsViewport.setViewPosition(0, keepScrollY);

        statusLabel->setText("Pasted " + juce::String((int)newIds.size()) + " clips", juce::dontSendNotification);
        statusLabel->setColour(juce::Label::textColourId, getAccentColor());
        return;
    }

    // Validate clipboard has content
    if (!clipboardClip.has_value()) {
        statusLabel->setText("Nothing to paste", juce::dontSendNotification);
        statusLabel->setColour(juce::Label::textColourId, DAWColors::textDim);
        return;
    }

    // Validate target track exists
    if (selectedTrackIndex < 0 || selectedTrackIndex >= static_cast<int>(tracks.size())) {
        statusLabel->setText("No track selected", juce::dontSendNotification);
        statusLabel->setColour(juce::Label::textColourId, DAWColors::textDim);
        return;
    }

    const size_t targetIdx = static_cast<size_t>(selectedTrackIndex);

    // Lock the viewport in place for the whole paste. Pasting must never move the
    // user's view — capture the scroll now and force it back at the very end,
    // regardless of what container/lane rebuilds do in between.
    const int keepScrollX = trackViewport.getViewPositionX();
    const int keepScrollY = trackViewport.getViewPositionY();

    // If target track has in-flight conversions, cancel them first. Otherwise
    // hammering Ctrl+V during a convert spawns racing jobs and the player keeps
    // getting rebuilt under stale state. We collect indices of clips that were
    // mid-conversion so they can be re-queued after the paste — they shouldn't
    // be orphaned in a half-converted state just because the user pasted.
    std::vector<size_t> reQueueIndices;
    if (trackIsConverting(targetIdx)) {
        instrumentProcessor->cancelJobsForTrack(targetIdx);
        auto& targetClips = tracks[targetIdx].clips;
        for (size_t i = 0; i < targetClips.size(); ++i) {
            auto& c = targetClips[i];
            const auto s = c.instrumentProcessingState;
            if (s == AudioClip::InstrumentProcessingState::Queued ||
                s == AudioClip::InstrumentProcessingState::Processing) {
                if (!c.originalData.empty()) c.resourceDataKeepingTrim(c.originalData);
                c.instrumentData.clear();
                c.convertedInstrument.clear();
                c.instrumentProcessingState = AudioClip::InstrumentProcessingState::None;
                reQueueIndices.push_back(i);
            }
        }
        refreshTrackOverlay(targetIdx);
    }

    // Save undo state before paste
    saveUndoState("Paste clip");

    // Create a new clip from clipboard at playhead position
    AudioClip newClip = clipboardClip.value();
    newClip.clipId = makeClipId();  // paste = brand new clip identity
    newClip.audioFileId.clear();    // fresh audio sidecar files
    newClip.deepCopyEffects();
    newClip.startPosition = playheadPosition;
    newClip.originalStartPosition = playheadPosition;
    // Keep originalData from source (allows trimming/expansion of pasted clip)

    // Reset the pasted clip's CONVERSION state to the target track's instrument
    // before collision detection. resourceDataKeepingTrim re-sources the audio
    // from the (full) originalData while preserving the chop window, so a
    // cut-down clip pastes cut-down — collisions already use the chopped render
    // length (getRenderLength == data.size()) and nothing re-expands afterward.
    const std::string& targetInstrument = tracks[targetIdx].instrumentName;
    if (targetInstrument != "Voice") {
        // Non-Voice target: always start from raw voice — instrument conversion
        // will re-run for this track's instrument below.
        newClip.resourceDataKeepingTrim(newClip.originalData);
        newClip.instrumentData.clear();
        newClip.convertedInstrument.clear();
        newClip.instrumentProcessingState = AudioClip::InstrumentProcessingState::None;
    } else {
        // Voice target: always re-source the visible audio from the raw voice so a
        // converted clipboard clip can never paste in still playing its instrument
        // audio — even if its instrumentData cache happened to be empty. Mirrors the
        // non-Voice branch and the track-level revert in onInstrumentChange.
        // resourceDataKeepingTrim no-ops when originalData is empty, so this is safe.
        newClip.resourceDataKeepingTrim(newClip.originalData);
        newClip.instrumentData.clear();
        newClip.convertedInstrument.clear();
        newClip.instrumentProcessingState = AudioClip::InstrumentProcessingState::None;
    }

    // Handle collisions with existing clips (now using final placed size)
    handleClipCollisions(targetIdx, newClip);

    // Add the new clip
    tracks[targetIdx].clips.push_back(newClip);

    // Kick off conversion now that the clip is in place. Non-Voice targets always
    // convert; a Voice target converts (autotune) only when the clip carries a key, so
    // a keyed clip pasted onto a Voice track keeps its key + per-note edits (re-applied
    // in onJobComplete) instead of dropping to raw voice.
    const int pastedIdx = static_cast<int>(tracks[targetIdx].clips.size()) - 1;
    const int pasteEffKeyRoot = (tracks[targetIdx].clips[pastedIdx].clipKeyRoot == -2)
        ? projectKeyRoot : tracks[targetIdx].clips[pastedIdx].clipKeyRoot;
    if (targetInstrument != "Voice" || pasteEffKeyRoot >= 0) {
        processClipForInstrument(targetIdx, pastedIdx);
    } else if (tracks[targetIdx].clips[pastedIdx].hasNoteOverrides()) {
        // Voice target, no key, but per-note edits/octave shift — render the voice to reflect
        // them (autotune per detectedNotes) so the edits are HEARD, not just shown.
        queueNoteEditRender(targetIdx, pastedIdx);
    }
    // Re-validate the pasted clip's data-keyed caches so its effects, tempo, and
    // volume envelope carry over. For non-Voice the conversion just queued reapplies
    // on completion (this is a skip for Queued clips); for Voice it re-renders the
    // wet FX on the reverted voice audio.
    reapplyClipPostProcessing(targetIdx, pastedIdx);

    // Re-queue conversion for any clips whose jobs we cancelled above. Skip if
    // the target is a Voice track (no conversion needed). processClipForInstrument
    // calls cancelJobsForClip internally so this is idempotent.
    if (tracks[targetIdx].instrumentName != "Voice") {
        for (size_t idx : reQueueIndices) {
            if (idx < tracks[targetIdx].clips.size()) {
                processClipForInstrument(targetIdx, idx);
            }
        }
    }

    // Update container size (handles screen extension if pasting beyond bounds)
    updateTrackContainerSize();

    // Update UI
    updateTrackLanes();
    repaint();
    if (playheadOverlay) playheadOverlay->repaint();

    // Rebuild player tracks (only the pasted track's buffer when playing)
    if (playing || recording) {
        refreshPlayerTracksAfterEdit({targetIdx});
    } else {
        player.clearTracks();
        for (const auto& track : tracks) {
            auto rendered = track.renderToBuffer();
            if (!rendered.empty()) {
                player.addTrack(rendered);
            }
        }
    }

    // Restore the exact pre-paste viewport position (captured at the top). This is
    // the guarantee that the view never shifts on paste, no matter where the clip
    // lands or what the UI-refresh calls did to the scroll.
    trackViewport.setViewPosition(keepScrollX, keepScrollY);
    controlsViewport.setViewPosition(0, keepScrollY); // keep controls' vertical in sync

    // Re-assert one message loop later, in case a deferred relayout/repaint nudges
    // the scroll after this function returns. Runs near-instantly (before the user
    // can scroll), so it can only undo an unwanted programmatic jump.
    juce::Component::SafePointer<MainComponent> safeThis(this);
    juce::MessageManager::callAsync([safeThis, keepScrollX, keepScrollY]() {
        if (auto* self = safeThis.getComponent()) {
            self->trackViewport.setViewPosition(keepScrollX, keepScrollY);
            self->controlsViewport.setViewPosition(0, keepScrollY);
        }
    });

    statusLabel->setText("Clip pasted", juce::dontSendNotification);
    statusLabel->setColour(juce::Label::textColourId, getAccentColor());
}

void MainComponent::onDuplicateClip() {
    // MASS-SELECTION (any marquee selection, 1+ clips): duplicate every selected clip
    // back-to-back right after its own counterpart (same per-clip behavior as the
    // single-clip path). Selecting the new duplicates lets repeated ⌘B keep marching
    // the group rightward.
    if (!selectedClipIds.empty()) {
        saveUndoState("Duplicate clips");

        // Each selected clip is duplicated immediately behind ITS OWN end (back-to-back,
        // no gap), independent of the others — a clip that sits further right duplicates
        // further right, not aligned to the longest/overall clip in the group.
        struct Dup { AudioClip clip; size_t track; };
        std::vector<Dup> dups;
        std::set<uint64_t> newIds;
        for (size_t t = 0; t < tracks.size(); ++t) {
            for (const auto& c : tracks[t].clips) {
                if (selectedClipIds.count(c.clipId) == 0) continue;
                AudioClip nc = c;
                nc.clipId = makeClipId();
                nc.audioFileId.clear();
                nc.deepCopyEffects();
                nc.startPosition = c.getEndPosition();    // right behind its own counterpart
                nc.originalStartPosition = nc.startPosition;
                newIds.insert(nc.clipId);
                dups.push_back({ std::move(nc), t });
            }
        }
        if (dups.empty()) return;

        // Protect the originals AND the new duplicates so they only carve non-selected clips.
        std::set<uint64_t> protect = selectedClipIds;
        protect.insert(newIds.begin(), newIds.end());
        std::set<size_t> affectedTracks;
        for (auto& d : dups) {
            handleClipCollisions(d.track, d.clip, &protect);
            tracks[d.track].clips.push_back(d.clip);
            affectedTracks.insert(d.track);
        }
        for (size_t t : affectedTracks) {
            std::sort(tracks[t].clips.begin(), tracks[t].clips.end(),
                      [](const AudioClip& a, const AudioClip& b) { return a.startPosition < b.startPosition; });
        }

        // Re-validate each duplicate's data-keyed caches (HQ stretch + wet FX) so the
        // copies keep their effects, tempo, and volume envelope. Data is unchanged for a
        // same-track duplicate, so this is a no-op there; it's belt-and-suspenders for
        // any duplicate that lands on a different-instrument track.
        for (uint64_t id : newIds) {
            size_t dt; int didx;
            if (findClipById(id, dt, didx)) reapplyClipPostProcessing(dt, didx);
        }

        // The duplicates become the new selection (back-to-back chaining on repeat ⌘B).
        selectedClipIds = newIds;
        nextDuplicatePosition = -1;  // group march is driven by selection, not the single-clip chain

        updateTrackContainerSize();
        updateTrackLanes();
        repaint();
        if (playheadOverlay) playheadOverlay->repaint();
        if (playing || recording) {
            refreshPlayerTracksAfterEdit(affectedTracks);
        } else {
            player.clearTracks();
            for (const auto& track : tracks) {
                auto rendered = track.renderToBuffer();
                if (!rendered.empty()) player.addTrack(rendered);
            }
        }

        statusLabel->setText("Duplicated " + juce::String((int)newIds.size())
                             + (newIds.size() == 1 ? " clip" : " clips"), juce::dontSendNotification);
        statusLabel->setColour(juce::Label::textColourId, getAccentColor());
        return;
    }

    // Validate track selection
    if (selectedTrackIndex < 0 || selectedTrackIndex >= static_cast<int>(tracks.size())) {
        statusLabel->setText("No track selected", juce::dontSendNotification);
        statusLabel->setColour(juce::Label::textColourId, DAWColors::textDim);
        return;
    }

    // Validate clip selection
    if (selectedClipIndex < 0 || selectedClipIndex >= static_cast<int>(tracks[selectedTrackIndex].clips.size())) {
        statusLabel->setText("No clip selected", juce::dontSendNotification);
        statusLabel->setColour(juce::Label::textColourId, DAWColors::textDim);
        return;
    }

    const AudioClip& sourceClip = tracks[selectedTrackIndex].clips[selectedClipIndex];

    // Determine where to place the duplicate
    int duplicatePosition;
    if (nextDuplicatePosition >= 0) {
        // Use the tracked position (for chained duplicates)
        duplicatePosition = nextDuplicatePosition;
    } else {
        // First duplicate - place right after the selected clip
        duplicatePosition = sourceClip.getEndPosition();
    }

    // Save undo state before duplicate
    saveUndoState("Duplicate clip");

    // Create the duplicate clip
    AudioClip newClip = sourceClip;
    newClip.clipId = makeClipId();  // duplicate = brand new clip identity
    newClip.audioFileId.clear();    // fresh audio sidecar files
    newClip.deepCopyEffects();
    newClip.startPosition = duplicatePosition;
    newClip.originalStartPosition = duplicatePosition;

    // Handle collisions with existing clips
    handleClipCollisions(static_cast<size_t>(selectedTrackIndex), newClip);

    // Add the new clip
    tracks[selectedTrackIndex].clips.push_back(newClip);

    // Re-validate the duplicate's data-keyed caches (HQ stretch + wet FX) so it keeps
    // its effects, tempo, and volume envelope. No-op for a same-track duplicate (data
    // unchanged); covers a duplicate that lands on a different-instrument track.
    reapplyClipPostProcessing(static_cast<size_t>(selectedTrackIndex),
                              static_cast<int>(tracks[selectedTrackIndex].clips.size()) - 1);

    // Update nextDuplicatePosition for chained duplicates
    nextDuplicatePosition = newClip.getEndPosition();

    // Update container size (handles screen extension if duplicating beyond bounds)
    updateTrackContainerSize();

    // Update UI
    updateTrackLanes();
    repaint();
    if (playheadOverlay) playheadOverlay->repaint();

    // Rebuild player tracks
    if (playing || recording) {
        refreshPlayerTracksAfterEdit({static_cast<size_t>(selectedTrackIndex)});
    } else {
        player.clearTracks();
        for (const auto& track : tracks) {
            auto rendered = track.renderToBuffer();
            if (!rendered.empty()) {
                player.addTrack(rendered);
            }
        }
    }

    statusLabel->setText("Clip duplicated", juce::dontSendNotification);
    statusLabel->setColour(juce::Label::textColourId, getAccentColor());
}
