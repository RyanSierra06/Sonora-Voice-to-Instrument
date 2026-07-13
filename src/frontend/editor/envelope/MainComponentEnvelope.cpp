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

bool MainComponent::isClipInEnvelopeEdit(size_t trackIndex, int clipIndex) const {
    if (trackIndex >= trackLanes.size() || !trackLanes[trackIndex]) return false;
    if (auto* w = trackLanes[trackIndex]->getWaveformComponent())
        return w->getEnvelopeEditClip() == clipIndex;
    return false;
}

WaveformComponent* MainComponent::envelopeEditWaveform() const {
    if (envelopeEditTrack < 0 || envelopeEditTrack >= static_cast<int>(trackLanes.size())
        || !trackLanes[envelopeEditTrack])
        return nullptr;
    return trackLanes[envelopeEditTrack]->getWaveformComponent();
}

void MainComponent::commitAndClearEnvelopeEditors() {
    for (size_t t = 0; t < trackLanes.size(); ++t) {
        if (!trackLanes[t]) continue;
        auto* w = trackLanes[t]->getWaveformComponent();
        if (!w) continue;
        int ci = w->getEnvelopeEditClip();
        if (ci >= 0 && t < tracks.size() && ci < static_cast<int>(tracks[t].clips.size())) {
            auto& c = tracks[t].clips[ci];
            if (c.isEnvelopeFlatUnity()) {  // drop a do-nothing baseline (audio-silent)
                c.volumeEnvelope.clear();
                c.volumeEnvelopeEnabled = false;
            }
        }
        w->setEnvelopeEditClip(-1);  // also repaints the lane
    }
    // Leave the modal "edit volume" state: the playhead reappears and the dim clears.
    envelopeEditTrack = -1;
    envelopeEditClipIdx = -1;
    // Discard the envelope-local undo history; the global barrier (if any) stays as the
    // session's single global undo step.
    envUndoStack.clear();
    envRedoStack.clear();
    envBarrierPushed = false;
    hideClipEditResetBar();  // drop the "Clear" chip when leaving the volume editor
    if (playheadOverlay) playheadOverlay->repaint();
    if (envelopeDotOverlay) envelopeDotOverlay->repaint();   // clear the on-top dot layer on exit
}

// Open (or close) the inline on-clip envelope editor for one clip. Only one clip can be
// in edit mode at a time, so every other lane's editor is cleared.
void MainComponent::toggleEnvelopeEditMode(size_t trackIndex, int clipIndex) {
    if (trackIndex >= tracks.size() || clipIndex < 0 ||
        clipIndex >= static_cast<int>(tracks[trackIndex].clips.size())) {
        return;
    }

    const bool alreadyEditing = isClipInEnvelopeEdit(trackIndex, clipIndex);

    // Volume, note, and fade editors are mutually exclusive — close any other open editor.
    if (isNoteEditing()) commitAndClearNoteEditors();
    if (isFadeEditing()) commitAndClearFadeEditors();

    // Exit any open editor (and clean its flat baseline) on every lane first. This also
    // clears the modal state (envelopeEditTrack) and restores the playhead.
    commitAndClearEnvelopeEditors();

    if (!alreadyEditing) {
        // Enter the focused MODAL "edit volume" state: stop playback, hide floating panels,
        // and dim everything but this clip (handled in PlayheadOverlay::paint).
        if (playing) onPlayClick();  // toggles playback off
        if (effectsPanel && effectsPanel->isVisible())   effectsPanel->hide();
        if (settingsPanel && settingsPanel->isVisible()) settingsPanel->hide();
        if (shortcutsPanel && shortcutsPanel->isVisible()) shortcutsPanel->hide();
        if (tempoPanel && tempoPanel->isVisible())       tempoPanel->setVisible(false);

        envelopeEditTrack = static_cast<int>(trackIndex);
        envelopeEditClipIdx = clipIndex;

        // Start a fresh envelope-local undo session. Capture the whole-state snapshot NOW
        // (before seeding) so a single global undo after exit reverts the entire session.
        envEntrySnapshot = snapshotState("Edit volume envelope");
        envBarrierPushed = false;
        envUndoStack.clear();
        envRedoStack.clear();

        auto& clip = tracks[trackIndex].clips[clipIndex];
        // Seed a flat 100% baseline (two end-dots at "normal volume") so there is a
        // visible, grabbable line to shape; the user then drags these or clicks to add
        // more dots. A purely-flat baseline is auto-cleared on exit (commitAndClear...).
        if (clip.volumeEnvelope.empty()) {
            // Seed at the visible window edges, in the original-audio (dataSrcOffset) domain.
            int W0 = clip.dataSrcOffset;
            int W1 = clip.dataSrcOffset + std::max(0, static_cast<int>(clip.data.size()) - 1);
            clip.volumeEnvelope.push_back({ W0, 1.0f });
            if (W1 > W0) clip.volumeEnvelope.push_back({ W1, 1.0f });
            clip.volumeEnvelopeEnabled = true;
        }
        if (trackIndex < trackLanes.size() && trackLanes[trackIndex])
            if (auto* w = trackLanes[trackIndex]->getWaveformComponent())
                w->setEnvelopeEditClip(clipIndex);

        if (playheadOverlay) { playheadOverlay->toFront(false); playheadOverlay->repaint(); }
        // Keep the envelope-dot layer ABOVE the playhead overlay (which was just brought to front).
        if (envelopeDotOverlay) { envelopeDotOverlay->toFront(false); envelopeDotOverlay->repaint(); }
        // Reveal the "Clear" chip slot (stays hidden until the user shapes a non-flat envelope).
        showClipEditResetBar(ClipResetBar::Mode::Envelope, trackIndex, clipIndex);
    }

    if (trackIndex < trackLanes.size() && trackLanes[trackIndex])
        trackLanes[trackIndex]->getWaveformComponent()->repaint();

    if (statusLabel) {
        statusLabel->setText(alreadyEditing ? "Volume editing off"
                                            : "Editing volume — drag dots; double-click a dot to remove; click off to finish",
                             juce::dontSendNotification);
        statusLabel->setColour(juce::Label::textColourId, getAccentColor());
    }
}

void MainComponent::clearEnvelope(size_t trackIndex, int clipIndex) {
    if (trackIndex >= tracks.size() || clipIndex < 0 ||
        clipIndex >= static_cast<int>(tracks[trackIndex].clips.size())) {
        return;
    }
    auto& clip = tracks[trackIndex].clips[clipIndex];
    if (clip.volumeEnvelope.empty() && !clip.volumeEnvelopeEnabled) return;

    // Inside the editor on this clip, clearing is an envelope-local step (so in-editor ⌘Z
    // restores it). Outside (the context-menu "Clear" used on a non-edited clip), it's a
    // normal app-wide undo step.
    const bool localUndo = isEnvelopeEditing()
                        && envelopeEditTrack == static_cast<int>(trackIndex)
                        && envelopeEditClipIdx == clipIndex;
    if (localUndo) pushEnvelopeUndoStep();
    else           saveUndoState("Clear envelope");
    clip.volumeEnvelope.clear();
    clip.volumeEnvelopeEnabled = false;

    if (isClipInEnvelopeEdit(trackIndex, clipIndex))
        if (auto* w = trackLanes[trackIndex]->getWaveformComponent())
            w->setEnvelopeEditClip(-1);

    if (trackIndex < trackLanes.size() && trackLanes[trackIndex])
        trackLanes[trackIndex]->getWaveformComponent()->repaint();
    rebuildPlayerTracks();
}

// In-editor "Clear" chip action: revert the envelope to a flat 100% baseline but KEEP the inline
// editor open (unlike clearEnvelope, which empties it and tears down the editable line). Mirrors
// resetNoteEdits (revert-to-default, stay editing). Re-seeds the same two end-dots as entry.
void MainComponent::resetEnvelopeInEditor(size_t trackIndex, int clipIndex) {
    if (trackIndex >= tracks.size() || clipIndex < 0 ||
        clipIndex >= static_cast<int>(tracks[trackIndex].clips.size())) {
        return;
    }
    auto& clip = tracks[trackIndex].clips[clipIndex];
    pushEnvelopeUndoStep();  // envelope-local step so in-editor ⌘Z restores the shaped envelope
    clip.volumeEnvelope.clear();
    // Re-seed a flat 100% baseline at the visible window edges (same as toggleEnvelopeEditMode).
    int W0 = clip.dataSrcOffset;
    int W1 = clip.dataSrcOffset + std::max(0, static_cast<int>(clip.data.size()) - 1);
    clip.volumeEnvelope.push_back({ W0, 1.0f });
    if (W1 > W0) clip.volumeEnvelope.push_back({ W1, 1.0f });
    clip.volumeEnvelopeEnabled = true;

    if (trackIndex < trackLanes.size() && trackLanes[trackIndex])
        trackLanes[trackIndex]->getWaveformComponent()->repaint();
    rebuildPlayerTracks();
}

// Apply an envelope edit from the inline editor: move / add / delete a breakpoint.
// The list is kept sorted ascending by sampleOffset. Undo is captured once at the start
// of a drag and for each discrete add/delete.
// Make the CURRENT visible window a self-contained, editable envelope region WITHOUT disturbing
// anything outside it. KEEP every existing point (interior + off-window — the off-window points
// are what a later re-expand reveals). Then add, only where missing: an editable end point at each
// window edge (W0/W1) — the grabbable dot — and a frozen "seal" point one sample OUTSIDE each edge
// (W0-1/W1+1) at the original gain there. The seal caps the outside region so dragging the edge dot
// only re-slopes the 1-sample [seal, edge] boundary + the in-window segments; the frozen region
// beyond the seal can never move. Idempotent (each piece is gated on hasPointAt), so it's safe to
// call before every edit and it re-seals the NEW edge after a re-expand.
void MainComponent::bakeEnvelopeWindowEndpoints(AudioClip& clip) {
    auto& env = clip.volumeEnvelope;
    const int dataLen = std::max(1, static_cast<int>(clip.data.size()));
    const int W0 = clip.dataSrcOffset;
    const int W1 = clip.dataSrcOffset + dataLen - 1;
    const int baseMax = clip.hasOriginalState()
        ? static_cast<int>(clip.originalData.size()) - 1 : W1;

    // Absolute-offset gain sampled from the current curve; getEnvelopeGainAtPosition takes a
    // visible-`data` index (idx = arg + dataSrcOffset) and does NOT clamp, so W0-1 / W1+1 work.
    auto gAtAbs = [&](int absOff) { return clip.getEnvelopeGainAtPosition(absOff - clip.dataSrcOffset); };
    auto hasPointAt = [&](int off) {
        for (const auto& p : env) if (p.sampleOffset == off) return true;
        return false;
    };

    // Sample every gain we need BEFORE mutating env (so later pushes don't skew earlier reads).
    const bool addSealL = clip.hasOriginalState() && (W0 - 1 >= 0)      && !hasPointAt(W0 - 1);
    const bool addEndL  = !hasPointAt(W0);
    const bool addEndR  = (W1 > W0) && !hasPointAt(W1);
    const bool addSealR = clip.hasOriginalState() && (W1 + 1 <= baseMax) && (W1 > W0) && !hasPointAt(W1 + 1);
    const float sealLGain = addSealL ? gAtAbs(W0 - 1) : 0.0f;
    const float gL         = addEndL  ? gAtAbs(W0)     : 0.0f;
    const float gR         = addEndR  ? gAtAbs(W1)     : 0.0f;
    const float sealRGain = addSealR ? gAtAbs(W1 + 1) : 0.0f;

    if (addSealL) env.push_back({ W0 - 1, sealLGain });
    if (addEndL)  env.push_back({ W0,     gL });
    if (addEndR)  env.push_back({ W1,     gR });
    if (addSealR) env.push_back({ W1 + 1, sealRGain });

    std::sort(env.begin(), env.end(),
              [](const AudioClip::EnvelopePoint& a, const AudioClip::EnvelopePoint& b) {
                  return a.sampleOffset < b.sampleOffset;
              });
    clip.volumeEnvelopeEnabled = true;
}

void MainComponent::onEnvelopeChange(size_t trackIndex, int clipIndex, int pointIndex,
                                     int sampleOffset, float gain, int action, bool isDragging) {
    if (trackIndex >= tracks.size() || clipIndex < 0 ||
        clipIndex >= static_cast<int>(tracks[trackIndex].clips.size())) {
        return;
    }

    // action 3 = "finish editing" (fired when the user clicks off the clip). Leave edit
    // mode on every lane and drop a do-nothing flat baseline so no dead line lingers.
    if (action == 3) {
        commitAndClearEnvelopeEditors();
        return;
    }

    static bool dragStarted = false;
    if (isDragging && !dragStarted) {
        pushEnvelopeUndoStep();
        dragStarted = true;
    }
    if (!isDragging && dragStarted && action == 0) {
        dragStarted = false; // end of a move drag
    }

    auto& clip = tracks[trackIndex].clips[clipIndex];
    auto& env = clip.volumeEnvelope;
    // Offsets are original-audio domain; clamp to the visible window [W0, W1].
    int W0 = clip.dataSrcOffset;
    int W1 = clip.dataSrcOffset + std::max(0, static_cast<int>(clip.data.size()) - 1);
    gain = juce::jlimit(0.0f, AudioClip::ENVELOPE_MAX_GAIN, gain);
    sampleOffset = juce::jlimit(W0, W1, sampleOffset);

    if (action == 4) {            // bake: seal the window boundaries + add editable edge points
        bakeEnvelopeWindowEndpoints(clip);
        if (trackIndex < trackLanes.size() && trackLanes[trackIndex])
            trackLanes[trackIndex]->getWaveformComponent()->repaint();
        if (envelopeDotOverlay) envelopeDotOverlay->repaint();   // keep the on-top dots in sync
        return;                   // curve unchanged (same audio); the follow-up move rebuilds
    }

    if (action == 1) {            // add
        pushEnvelopeUndoStep();
        // Seal the window boundaries FIRST (idempotent) so a clicked interior point sits inside a
        // self-contained region and can't dangle toward an off-window point and tilt the frozen
        // outside. No-op for a plain full clip (edges already have points, nothing outside).
        if (!env.empty())
            bakeEnvelopeWindowEndpoints(clip);
        env.push_back({ sampleOffset, gain });
        std::sort(env.begin(), env.end(),
                  [](const AudioClip::EnvelopePoint& a, const AudioClip::EnvelopePoint& b) {
                      return a.sampleOffset < b.sampleOffset;
                  });
        clip.volumeEnvelopeEnabled = true;
    } else if (action == 2) {     // delete
        if (pointIndex >= 0 && pointIndex < static_cast<int>(env.size())) {
            pushEnvelopeUndoStep();
            env.erase(env.begin() + pointIndex);
            if (env.empty()) clip.volumeEnvelopeEnabled = false;
        }
    } else {                      // move
        if (pointIndex >= 0 && pointIndex < static_cast<int>(env.size())) {
            env[pointIndex].sampleOffset = sampleOffset;
            env[pointIndex].gain = gain;
        }
    }

    if (trackIndex < trackLanes.size() && trackLanes[trackIndex])
        trackLanes[trackIndex]->getWaveformComponent()->repaint();
    if (envelopeDotOverlay) envelopeDotOverlay->repaint();   // keep the on-top dots in sync

    refreshClipEditResetBar();  // chip appears once the envelope is non-flat, hides when back at 100%

    // Only rebuild player buffers on a completed gesture (not every drag frame).
    if (!isDragging)
        rebuildPlayerTracks();
}

// Capture the editing clip's pre-change envelope onto the local undo stack. The FIRST
// such step of a session also pushes ONE global barrier (the pre-entry whole-state
// snapshot) so the entire session is a single app-wide undo step after exiting.
void MainComponent::pushEnvelopeUndoStep() {
    if (!isEnvelopeEditing()) return;
    if (envelopeEditTrack >= static_cast<int>(tracks.size())
        || envelopeEditClipIdx < 0
        || envelopeEditClipIdx >= static_cast<int>(tracks[envelopeEditTrack].clips.size()))
        return;

    if (!envBarrierPushed) {
        undoStack.push_back(envEntrySnapshot);
        redoStack.clear();
        if (undoStack.size() > MAX_UNDO_LEVELS) undoStack.erase(undoStack.begin());
        envBarrierPushed = true;
    }

    const auto& clip = tracks[envelopeEditTrack].clips[envelopeEditClipIdx];
    envUndoStack.push_back({ clip.volumeEnvelope, clip.volumeEnvelopeEnabled });
    envRedoStack.clear();
    if (envUndoStack.size() > MAX_UNDO_LEVELS) envUndoStack.erase(envUndoStack.begin());
}

// Envelope-local undo/redo: swap the editing clip's breakpoint list with a stack snapshot.
// No lane rebuild / no edit-mode loss, so the modal editor stays open.
void MainComponent::envelopeUndo() {
    if (!isEnvelopeEditing() || envUndoStack.empty()) {
        if (statusLabel) {
            statusLabel->setText("Nothing to undo", juce::dontSendNotification);
            statusLabel->setColour(juce::Label::textColourId, DAWColors::textDim);
        }
        return;
    }
    if (envelopeEditTrack >= static_cast<int>(tracks.size())
        || envelopeEditClipIdx >= static_cast<int>(tracks[envelopeEditTrack].clips.size())) return;
    auto& clip = tracks[envelopeEditTrack].clips[envelopeEditClipIdx];
    envRedoStack.push_back({ clip.volumeEnvelope, clip.volumeEnvelopeEnabled });
    auto s = envUndoStack.back();
    envUndoStack.pop_back();
    clip.volumeEnvelope = s.points;
    clip.volumeEnvelopeEnabled = s.enabled;
    if (auto* w = envelopeEditWaveform()) w->setEnvelopeSelectedPoint(-1);  // indices shifted; also repaints
    rebuildPlayerTracks();
    refreshClipEditResetBar();
    if (statusLabel) {
        statusLabel->setText("Undo (volume envelope)", juce::dontSendNotification);
        statusLabel->setColour(juce::Label::textColourId, getAccentColor());
    }
}

void MainComponent::envelopeRedo() {
    if (!isEnvelopeEditing() || envRedoStack.empty()) {
        if (statusLabel) {
            statusLabel->setText("Nothing to redo", juce::dontSendNotification);
            statusLabel->setColour(juce::Label::textColourId, DAWColors::textDim);
        }
        return;
    }
    if (envelopeEditTrack >= static_cast<int>(tracks.size())
        || envelopeEditClipIdx >= static_cast<int>(tracks[envelopeEditTrack].clips.size())) return;
    auto& clip = tracks[envelopeEditTrack].clips[envelopeEditClipIdx];
    envUndoStack.push_back({ clip.volumeEnvelope, clip.volumeEnvelopeEnabled });
    auto s = envRedoStack.back();
    envRedoStack.pop_back();
    clip.volumeEnvelope = s.points;
    clip.volumeEnvelopeEnabled = s.enabled;
    if (auto* w = envelopeEditWaveform()) w->setEnvelopeSelectedPoint(-1);  // indices shifted; also repaints
    rebuildPlayerTracks();
    refreshClipEditResetBar();
    if (statusLabel) {
        statusLabel->setText("Redo (volume envelope)", juce::dontSendNotification);
        statusLabel->setColour(juce::Label::textColourId, getAccentColor());
    }
}

// Full-window layer that paints the volume-envelope handle DOTS on top of everything (the clip
// border, adjacent clips after a cut, and the edit dim). Mirrors FadeDotOverlay::paint: it draws in
// the envelope-edited waveform's coordinate space via a translation transform, so the far/edge dots
// on a clip jammed against the track-controls column stick out in FRONT instead of being clipped by
// the lane viewport. Purely visual; the envelope line/fill stay in-lane and the dots are grabbed via
// the waveform (routed through PlayheadOverlay).
void MainComponent::EnvelopeDotOverlay::paint(juce::Graphics& g) {
    if (!owner.isEnvelopeEditing()) return;
    auto* wf = owner.envelopeEditWaveform();
    if (!wf || !wf->isShowing()) return;
    const int t = owner.envelopeEditTrack, ci = owner.envelopeEditClipIdx;
    if (t < 0 || t >= static_cast<int>(owner.tracks.size())) return;
    if (ci < 0 || ci >= static_cast<int>(owner.tracks[t].clips.size())) return;
    const auto& clip = owner.tracks[t].clips[ci];

    // Map the waveform's local coords into this overlay's (accounting for scroll + viewport offset),
    // exactly like FadeDotOverlay. The overlay spans the FULL window, but its PAINT is clipped to the
    // timeline column so the dots never draw over the track-controls menu — the user's constraint.
    const juce::Point<float> origin = getLocalPoint(wf, juce::Point<float>(0.0f, 0.0f));
    g.saveState();
    // Same menu clamp as the fade overlay (window coords, set BEFORE the transform):
    //   Right: viewport left + content width (excludes the vertical scrollbar).
    //   Left:  the menu boundary normally; EXCEPTION — when scrolled fully left, a clip at the 0s mark
    //          may overhang the menu by an edge dot's radius so its edge dot shows in full, in front.
    //          Any horizontal scroll pushes that content back UNDER the menu, so it clips behind.
    //   Top/Bottom: the lane region, so a clip scrolled up ducks BEHIND the top bar (transport +
    //          ruler); a track-1 clip may sit in front of the ruler until scrolled (the top grace).
    const int dotR = 8;   // envelope active dot radius (size 16 -> r 8)
    g.reduceClipRegion(owner.timelineOverlayBand(dotR + 2));
    g.addTransform(juce::AffineTransform::translation(origin.x, origin.y));
    wf->drawEnvelopeHandleDots(g, clip, ci, 1.0f);   // the handle dots, on top
    g.restoreState();
}
