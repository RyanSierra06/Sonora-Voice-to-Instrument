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
// ==================== Undo System ====================

// The "converting" flag is TRANSIENT: it's only meaningful while a job is actually
// in flight. A captured state is a settled point-in-time, and undo/redo cancels all
// jobs before applying one — so a state that carried Queued/Processing would restore
// a spinner with no job to ever clear it (perpetual "Converting…"). Normalize it away
// so undo/redo can never resurrect a stuck spinner; restoreFromState() re-drives any
// conversion the restored state genuinely still needs.
void MainComponent::normalizeTransientConversionState(std::vector<TrackInfo>& capturedTracks) {
    for (auto& tr : capturedTracks)
        for (auto& c : tr.clips)
            if (c.instrumentProcessingState == AudioClip::InstrumentProcessingState::Queued ||
                c.instrumentProcessingState == AudioClip::InstrumentProcessingState::Processing)
                c.instrumentProcessingState = AudioClip::InstrumentProcessingState::None;
}

UndoState MainComponent::snapshotState(const std::string& description) const {
    UndoState state;
    state.description = description;
    state.tracks = tracks;                       // full structure: clips + all metadata
    // effects is a vector<shared_ptr<AudioEffect>>, so the copy above ALIASES the live
    // effect objects. Deep-copy them so the snapshot is independent: a later slider drag
    // mutates the live objects, not this stored snapshot, so undo can revert to here.
    for (auto& tr : state.tracks)
        for (auto& c : tr.clips)
            c.deepCopyEffects();

    normalizeTransientConversionState(state.tracks);
    state.selectedTrackIndex = selectedTrackIndex;
    state.selectedClipIndex = selectedClipIndex;
    return state;
}

// Restore a full snapshot. Track count, metadata and clips are all restored, so this
// undoes add/remove-track as well as clip edits. This is a TRUE full restore: a clip's
// effect chain, cached wet render (fxLeft/fxRight/fxDisplay/fxRenderedKey), volume
// envelope and clip volume all revert/redo with the snapshot — nothing is preserved
// live. The snapshot holds these by value, so moving it into `tracks` brings back
// the snapshot's own wet (internally consistent with the restored audio, so the waveform
// draws the correct reverted shape). applyAllClipEffectsToPlayer() then reconciles the
// wet caches: clips with no active effects are cleared (draw dry), clips whose wet is
// stale re-render in the background (the displayWaveform size-guard shows dry meanwhile),
// and clips whose wet still matches are kept untouched (instant correct visual + audio).
void MainComponent::restoreFromState(UndoState&& state) {
    // Capture the current viewport so undo/redo keeps the user where they are. Step 5
    // force-rebuilds the track lanes + container, which otherwise snaps the scroll back
    // to the top-left; we re-assert this position at the end (and one loop later).
    const int keepScrollX = trackViewport.getViewPositionX();
    const int keepScrollY = trackViewport.getViewPositionY();

    // 1. In-flight conversions were already cancelled by onUndo/onRedo (the only two
    //    callers) BEFORE they moved the live tracks out, so nothing to cancel here.

    // 2. Restore the whole track structure (audio, effects, envelope, clip volume).
    //    The state is consumed: moving avoids re-copying every clip's audio buffers.
    tracks = std::move(state.tracks);
    // The assignment aliases the snapshot's effect shared_ptrs; deep-copy so the LIVE
    // clips own independent effect objects and never mutate a stored undo/redo snapshot.
    for (auto& tr : tracks)
        for (auto& c : tr.clips)
            c.deepCopyEffects();
    // A restored snapshot must never re-materialize a sub-8px slanted fade sliver.
    for (auto& tr : tracks)
        for (auto& c : tr.clips)
            c.collapseTinyFades();

    // The live preview is transient and never part of an undo step; drop any that
    // rode in on the snapshot copy and cancel a pending render so no stale shape
    // or sound survives the restore.
    if (previewProcessor) previewProcessor->cancel();
    invalidatePreviewBaseMix();
    for (auto& tr : tracks)
        for (auto& c : tr.clips)
            c.clearFxPreview();

    // 3. Reconcile each clip's wet FX cache to its restored audio + effects.
    applyAllClipEffectsToPlayer();

    // 4. Restore selection (clamped); drop the mass-selection to avoid stale ids.
    clearMultiSelection();
    selectedTrackIndex = state.selectedTrackIndex;
    if (selectedTrackIndex >= static_cast<int>(tracks.size())) selectedTrackIndex = static_cast<int>(tracks.size()) - 1;
    if (selectedTrackIndex < 0 && !tracks.empty()) selectedTrackIndex = 0;
    selectedClipIndex = state.selectedClipIndex;
    if (selectedTrackIndex < 0 || selectedTrackIndex >= static_cast<int>(tracks.size())
        || selectedClipIndex >= static_cast<int>(tracks[selectedTrackIndex].clips.size())) {
        selectedClipIndex = -1;
    }

    // 5. Rebuild UI (updateTrackLanes recreates panels/lanes/overlays when the count
    //    changed) + player. Force a lane rebuild so restored metadata always shows.
    if (trackLanes.size() == tracks.size()) trackLanes.clear();  // force full rebuild path
    updateTrackLanes();
    updateTrackContainerSize();
    for (size_t t = 0; t < tracks.size(); ++t) refreshTrackOverlay(t);

    // Re-drive any conversion the restored state genuinely still needs. snapshotState()
    // dropped the transient Queued/Processing flag and step 1 cancelled every job, so a
    // clip that was mid-conversion when this snapshot was taken now reads as None but its
    // restored track instrument/key still demands a conversion. Re-queue exactly those
    // (clipNeedsConversion gates out cache hits / Voice-no-key / already-Done clips, so an
    // ordinary undo causes no spurious re-conversion). This restores the invariant that a
    // clip is Queued/Processing iff a real job exists for it, so the spinner always resolves.
    if (instrumentProcessor) {
        for (size_t t = 0; t < tracks.size(); ++t) {
            for (size_t c = 0; c < tracks[t].clips.size(); ++c) {
                const auto& clip = tracks[t].clips[c];
                if (clip.isFxClip) continue;
                if (clipNeedsConversion(t, clip))
                    processClipForInstrument(t, c);
            }
        }
    }

    if (playing || recording) {
        rebuildPlayerTracksInPlace();
    } else {
        // Transport stopped: preparePlayback() fully re-renders every track on the next
        // Play press anyway, so rendering here would be pure waste (it was the dominant
        // cost of undo/redo on large projects). Just drop the stale buffers/mapping.
        // Background wet renders finishing after this are safe: their player swap in
        // effectProcessor->onJobComplete is gated on playing/recording.
        player.clearTracks();
        playbackTrackMapping.clear();
    }
    // 6. If the effects menu is open, re-sync its sliders to the restored clip so the
    //    panel visibly follows undo/redo (rebuildSections is bounds-guarded).
    if (effectsPanel && effectsPanel->isVisible())
        effectsPanel->refreshControlsFromClip();

    // 7. If the modal note editor is open, the forced lane rebuild above dropped the
    //    waveform's note-edit flag — re-assert it so the inline editor (and its bars)
    //    survive undo/redo instead of leaving a dimmed, empty modal. If the edited clip
    //    no longer exists in the restored state, exit the editor cleanly.
    if (isNoteEditing()) {
        if (noteEditTrack >= 0 && noteEditTrack < static_cast<int>(tracks.size())
            && noteEditClipIdx >= 0
            && noteEditClipIdx < static_cast<int>(tracks[noteEditTrack].clips.size())
            && noteEditTrack < static_cast<int>(trackLanes.size()) && trackLanes[noteEditTrack]) {
            if (auto* w = trackLanes[noteEditTrack]->getWaveformComponent())
                w->setNoteEditClip(noteEditClipIdx);
            // Re-show the shift toolbars (the lane rebuild can re-front the overlay over them)
            // so they stay visible/clickable and their readout + enable-state follow undo/redo.
            showNoteShiftToolbars(static_cast<size_t>(noteEditTrack), noteEditClipIdx);
        } else {
            commitAndClearNoteEditors();
        }
    }

    // Restore the pre-undo/redo viewport (captured at the top) so the view never jumps to
    // the top-left, then re-assert one message loop later in case a deferred relayout nudges
    // the scroll after this returns (same guard the paste path uses). setViewPosition clamps
    // to the rebuilt container, so a smaller restored project just lands at the nearest edge.
    trackViewport.setViewPosition(keepScrollX, keepScrollY);
    controlsViewport.setViewPosition(0, keepScrollY);
    juce::Component::SafePointer<MainComponent> safeThis(this);
    juce::MessageManager::callAsync([safeThis, keepScrollX, keepScrollY]() {
        if (auto* self = safeThis.getComponent()) {
            self->trackViewport.setViewPosition(keepScrollX, keepScrollY);
            self->controlsViewport.setViewPosition(0, keepScrollY);
        }
    });

    repaint();
    if (playheadOverlay) playheadOverlay->repaint();
}

void MainComponent::saveUndoState(const std::string& description) {
    undoStack.push_back(snapshotState(description));

    // Clear redo stack when a new action is performed (standard undo/redo behavior)
    redoStack.clear();

    // Limit undo stack size
    if (undoStack.size() > MAX_UNDO_LEVELS) {
        undoStack.erase(undoStack.begin());
    }
}

// Capture the CURRENT state by MOVING the live tracks out (the caller is about to
// replace them wholesale from a stack entry, so nothing copies). deepCopyEffects()
// still runs: a live component may retain shared_ptrs to the moved effect objects
// (e.g. the effects panel until it re-syncs), and fresh clones guarantee the stored
// snapshot can never be mutated behind our back. That copy is parameter structs only
// — the audio buffers transfer without copying, which is the whole point.
UndoState MainComponent::captureStateByMove() {
    UndoState cur;
    cur.description = "Current state";
    cur.tracks = std::move(tracks);
    for (auto& tr : cur.tracks)
        for (auto& c : tr.clips)
            c.deepCopyEffects();
    normalizeTransientConversionState(cur.tracks);
    cur.selectedTrackIndex = selectedTrackIndex;
    cur.selectedClipIndex = selectedClipIndex;
    return cur;
}

void MainComponent::onUndo() {
    if (undoStack.empty()) {
        statusLabel->setText("Nothing to undo", juce::dontSendNotification);
        statusLabel->setColour(juce::Label::textColourId, DAWColors::textDim);
        return;
    }

    // Cancel in-flight conversions BEFORE moving the live tracks out (restoreFromState
    // used to do this, but it now receives an already-captured state).
    if (instrumentProcessor)
        for (size_t t = 0; t < tracks.size(); ++t) instrumentProcessor->cancelJobsForTrack(t);

    // Save current state to the redo stack before undoing (move — no audio copies).
    redoStack.push_back(captureStateByMove());
    if (redoStack.size() > MAX_UNDO_LEVELS) redoStack.erase(redoStack.begin());

    UndoState state = std::move(undoStack.back());
    undoStack.pop_back();
    const juce::String description(state.description);
    restoreFromState(std::move(state));

    statusLabel->setText("Undo: " + description, juce::dontSendNotification);
    statusLabel->setColour(juce::Label::textColourId, getAccentColor());
}

void MainComponent::onRedo() {
    if (redoStack.empty()) {
        statusLabel->setText("Nothing to redo", juce::dontSendNotification);
        statusLabel->setColour(juce::Label::textColourId, DAWColors::textDim);
        return;
    }

    // Cancel in-flight conversions BEFORE moving the live tracks out (see onUndo).
    if (instrumentProcessor)
        for (size_t t = 0; t < tracks.size(); ++t) instrumentProcessor->cancelJobsForTrack(t);

    // Save current state to the undo stack before redoing (move — no audio copies).
    undoStack.push_back(captureStateByMove());
    if (undoStack.size() > MAX_UNDO_LEVELS) undoStack.erase(undoStack.begin());

    UndoState state = std::move(redoStack.back());
    redoStack.pop_back();
    const juce::String description(state.description);
    restoreFromState(std::move(state));

    statusLabel->setText("Redo: " + description, juce::dontSendNotification);
    statusLabel->setColour(juce::Label::textColourId, getAccentColor());
}
