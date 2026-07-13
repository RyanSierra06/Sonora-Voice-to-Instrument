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

// ===== Fade in / out editor (mirrors the volume-envelope modal editor) =====
bool MainComponent::isClipInFadeEdit(size_t trackIndex, int clipIndex) const {
    if (trackIndex >= trackLanes.size() || !trackLanes[trackIndex]) return false;
    if (auto* w = trackLanes[trackIndex]->getWaveformComponent())
        return w->getFadeEditClip() == clipIndex;
    return false;
}

WaveformComponent* MainComponent::fadeEditWaveform() const {
    if (fadeEditTrack < 0 || fadeEditTrack >= static_cast<int>(trackLanes.size())
        || !trackLanes[fadeEditTrack])
        return nullptr;
    return trackLanes[fadeEditTrack]->getWaveformComponent();
}

void MainComponent::commitAndClearFadeEditors() {
    for (size_t t = 0; t < trackLanes.size(); ++t) {
        if (!trackLanes[t]) continue;
        if (auto* w = trackLanes[t]->getWaveformComponent())
            w->setFadeEditClip(-1);  // also repaints the lane
    }
    // Leave the modal "edit fades" state: the playhead reappears and the dim clears.
    fadeEditTrack = -1;
    fadeEditClipIdx = -1;
    // Discard the fade-local undo history; the global barrier (if any) stays as the
    // session's single global undo step.
    fadeUndoStack.clear();
    fadeRedoStack.clear();
    fadeBarrierPushed = false;
    hideClipEditResetBar();  // drop the "Clear" chip when leaving the fade editor
    if (playheadOverlay) playheadOverlay->repaint();
    if (fadeDotOverlay) fadeDotOverlay->repaint();   // clear the on-top dot layer when leaving the editor
}

// Open (or close) the inline on-clip fade editor for one clip. Only one inline editor can be
// active at a time, so any open volume/note editor is closed first. Mirrors toggleEnvelopeEditMode.
void MainComponent::toggleFadeEditMode(size_t trackIndex, int clipIndex) {
    if (trackIndex >= tracks.size() || clipIndex < 0 ||
        clipIndex >= static_cast<int>(tracks[trackIndex].clips.size())) {
        return;
    }

    const bool alreadyEditing = isClipInFadeEdit(trackIndex, clipIndex);

    // The inline editors are mutually exclusive — close any open volume/note editor.
    if (isEnvelopeEditing()) commitAndClearEnvelopeEditors();
    if (isNoteEditing()) commitAndClearNoteEditors();
    commitAndClearFadeEditors();

    if (!alreadyEditing) {
        // Enter the focused MODAL "edit fades" state: stop playback, hide floating panels,
        // and dim everything but this clip (handled in PlayheadOverlay::paint).
        if (playing) onPlayClick();  // toggles playback off
        if (effectsPanel && effectsPanel->isVisible())   effectsPanel->hide();
        if (settingsPanel && settingsPanel->isVisible()) settingsPanel->hide();
        if (shortcutsPanel && shortcutsPanel->isVisible()) shortcutsPanel->hide();
        if (tempoPanel && tempoPanel->isVisible())       tempoPanel->setVisible(false);

        fadeEditTrack = static_cast<int>(trackIndex);
        fadeEditClipIdx = clipIndex;

        // Start a fresh fade-local undo session. Capture the whole-state snapshot NOW so a
        // single global undo after exit reverts the entire session. No baseline is seeded —
        // the handles start at the top corners (fadeIn = fadeOut = 0).
        fadeEntrySnapshot = snapshotState("Edit fades");
        fadeBarrierPushed = false;
        fadeUndoStack.clear();
        fadeRedoStack.clear();

        if (trackIndex < trackLanes.size() && trackLanes[trackIndex])
            if (auto* w = trackLanes[trackIndex]->getWaveformComponent())
                w->setFadeEditClip(clipIndex);

        if (playheadOverlay) { playheadOverlay->toFront(false); playheadOverlay->repaint(); }
        // Keep the fade-dot layer ABOVE the playhead overlay (which was just brought to front).
        if (fadeDotOverlay) { fadeDotOverlay->toFront(false); fadeDotOverlay->repaint(); }
        // Reveal the "Clear" chip slot (stays hidden until the clip actually has a fade).
        showClipEditResetBar(ClipResetBar::Mode::Fade, trackIndex, clipIndex);
    }

    if (trackIndex < trackLanes.size() && trackLanes[trackIndex])
        trackLanes[trackIndex]->getWaveformComponent()->repaint();
    if (fadeDotOverlay) fadeDotOverlay->repaint();

    if (statusLabel) {
        statusLabel->setText(alreadyEditing ? "Fade editing off"
                                            : "Editing fades — drag the top corners in; click off to finish",
                             juce::dontSendNotification);
        statusLabel->setColour(juce::Label::textColourId, getAccentColor());
    }
}

void MainComponent::clearFades(size_t trackIndex, int clipIndex) {
    if (trackIndex >= tracks.size() || clipIndex < 0 ||
        clipIndex >= static_cast<int>(tracks[trackIndex].clips.size())) {
        return;
    }
    auto& clip = tracks[trackIndex].clips[clipIndex];
    if (!clip.hasFades()) return;

    // Inside the editor on this clip, clearing is a fade-local step (so in-editor ⌘Z restores
    // it). Outside (the context-menu "Clear" on a non-edited clip), it's a normal undo step.
    const bool localUndo = isFadeEditing()
                        && fadeEditTrack == static_cast<int>(trackIndex)
                        && fadeEditClipIdx == clipIndex;
    if (localUndo) pushFadeUndoStep();
    else           saveUndoState("Clear fades");
    clip.fadeInStartBase = 0;  clip.fadeInEndBase  = 0;   // collapse both fades (end == start -> none)
    clip.fadeOutStartBase = 0; clip.fadeOutEndBase = 0;
    clip.fadeInTopGain  = 1.0f; clip.fadeOutTopGain = 1.0f;
    clip.fadeInMidBase = 0;  clip.fadeInMidGain  = 0.0f;  clip.fadeOutMidBase = 0; clip.fadeOutMidGain = 0.0f;
    clip.fadeInCurve = 1.0f;    clip.fadeOutCurve = 1.0f;
    clip.fadeInSamples = 0;  clip.fadeOutSamples = 0;  clip.fadeInOffset = 0; clip.fadeOutOffset = 0;
    clip.fadeInRigid = false; clip.fadeOutRigid = false;

    if (trackIndex < trackLanes.size() && trackLanes[trackIndex])
        trackLanes[trackIndex]->getWaveformComponent()->repaint();
    if (fadeDotOverlay) fadeDotOverlay->repaint();
    rebuildPlayerTracks();
}

void MainComponent::onFadeChange(size_t trackIndex, int clipIndex, int handle, int newLenSamples,
                                 int action, bool isDragging, int newTopGainMilli) {
    if (trackIndex >= tracks.size() || clipIndex < 0 ||
        clipIndex >= static_cast<int>(tracks[trackIndex].clips.size())) {
        return;
    }

    // action 3 = "finish editing" (fired when the user clicks off the clip).
    if (action == 3) {
        commitAndClearFadeEditors();
        return;
    }

    // Push ONE local undo step at the start of a drag gesture (also drops the global barrier).
    static bool fadeDragStarted = false;
    if (isDragging && !fadeDragStarted) {
        pushFadeUndoStep();
        fadeDragStarted = true;
    }
    if (!isDragging) fadeDragStarted = false;

    auto& clip = tracks[trackIndex].clips[clipIndex];
    const int len = static_cast<int>(clip.data.size());

    // action 5 = set a fade's 2D MID control point (the draggable middle dot): newLenSamples = the new
    // midBase (absolute base samples), newTopGainMilli = its gain * 1000. handle 2 = fade-in, 3 = out.
    // clampFadeInMid/Out keeps it monotonic and below/left of the top dot. No-op if the fade is absent.
    if (action == 5) {
        const float midG = juce::jlimit(0.0f, 1.0f, newTopGainMilli / 1000.0f);   // only the GAIN (Y); X is locked
        if (handle == 2 && clip.hasFadeIn()) {
            clip.fadeInMidGain = midG; clip.clampFadeInMid();
        } else if (handle == 3 && clip.hasFadeOut()) {
            clip.fadeOutMidGain = midG; clip.clampFadeOutMid();
        }
        if (trackIndex < trackLanes.size() && trackLanes[trackIndex])
            trackLanes[trackIndex]->getWaveformComponent()->repaint();
        if (fadeDotOverlay) fadeDotOverlay->repaint();
        if (!isDragging)
            rebuildPlayerTracks();
        return;
    }

    // action 7 = BAKE a cut-off fade (inner anchor off-screen) into an in-window self-contained fade:
    // bring the inner anchor to the window edge and re-fit the curve through the visible start/mid/end
    // so the shape is preserved (no jump). This OVERWRITES the off-screen part, so a later extend won't
    // re-expand the fade — the user chose to edit before extending (extending FIRST instead restores the
    // full fade). After this the length dot is a normal, freely draggable completion (never stuck).
    if (action == 7) {
        if ((handle == 0 || handle == 2) && clip.hasFadeIn()) {
            // Completion off-screen RIGHT -> bring it to the window edge, reproducing the visible head
            // EXACTLY (read the edge + new-midpoint gains off the current curve; the parabola is fixed by
            // start+mid+edge -> no taper change). Start off-screen LEFT -> bring the bottom (gain 0) to
            // the corner (a deliberate change; the left of the curve drops to 0).
            if (clip.fadeInEndBase > clip.dataSrcOffset + len) {
                const float edgeG = clip.fadeInGainAt(std::max(0, len - 1));
                const int   midB  = (clip.fadeInStartBase + clip.dataSrcOffset + len) / 2;
                const float midG  = clip.fadeInGainAt(midB - clip.dataSrcOffset);
                clip.fadeInEndBase = clip.dataSrcOffset + len;
                clip.fadeInTopGain = juce::jlimit(0.0f, 1.0f, edgeG);
                clip.fadeInMidGain = midG;
            }
            if (clip.fadeInStartBase < clip.dataSrcOffset)
                clip.fadeInStartBase = clip.dataSrcOffset;
            clip.clampFadeInMid();                                         // X locks to the midpoint
        } else if ((handle == 1 || handle == 3) && clip.hasFadeOut()) {
            if (clip.fadeOutStartBase < clip.dataSrcOffset) {              // inner start off-screen LEFT
                const float edgeG = clip.fadeOutGainAt(0);
                const int   midB  = (clip.dataSrcOffset + clip.fadeOutEndBase) / 2;
                const float midG  = clip.fadeOutGainAt(midB - clip.dataSrcOffset);
                clip.fadeOutStartBase = clip.dataSrcOffset;
                clip.fadeOutTopGain = juce::jlimit(0.0f, 1.0f, edgeG);
                clip.fadeOutMidGain = midG;
            }
            if (clip.fadeOutEndBase > clip.dataSrcOffset + len)            // outer edge off-screen RIGHT -> corner
                clip.fadeOutEndBase = clip.dataSrcOffset + len;
            clip.clampFadeOutMid();
        }
        if (trackIndex < trackLanes.size() && trackLanes[trackIndex])
            trackLanes[trackIndex]->getWaveformComponent()->repaint();
        if (fadeDotOverlay) fadeDotOverlay->repaint();
        if (!isDragging)
            rebuildPlayerTracks();
        return;
    }

    // action 6 = move an existing fade's INNER base anchor directly (absolute base samples), PRESERVING
    // the outer (possibly off-screen) anchor. This is the delta-based editing path for an existing fade:
    // the off-screen part of a cut-off fade is kept, so a click is a no-op and small drags stay subtle.
    // No-op if the fade doesn't exist (a pure click on a rest dot must never create a sliver).
    if (action == 6) {
        const int g = clip.fadeDotGapSamples();
        auto applyTop6 = [&](float& topG) {
            if (newTopGainMilli >= 0) topG = juce::jlimit(0.0f, 1.0f, newTopGainMilli / 1000.0f);
        };
        if (handle == 0 && clip.hasFadeIn()) {
            // Keep the mid's gain at the same FRACTION of the top gain so the curve shape is preserved as
            // the top dot moves (the mid's X is auto-locked to the new midpoint by clampFadeInMid, so the
            // two dots move as one cohesive unit — the mid no longer "sticks").
            const float mGFrac = juce::jlimit(0.0f, 1.0f, clip.fadeInMidGain / std::max(1.0e-4f, clip.fadeInTopGain));
            applyTop6(clip.fadeInTopGain);
            int v = std::max(clip.fadeInStartBase, newLenSamples);       // may reach the start edge -> collapse
            if (clip.hasFadeOut())                                       // never cross the fade-out
                v = std::min(v, std::max(clip.fadeInStartBase + 1, clip.fadeOutStartBase - g));
            clip.fadeInEndBase = v;
            // Preserve a genuine (above-chord) shape, but never let a degenerate/zero mid clamp down to
            // the sag floor (0.25T, below the 0.5T chord) — reseed the equal-power ∩ bulge instead.
            if (mGFrac >= 0.5f) { clip.fadeInMidGain = mGFrac * clip.fadeInTopGain; clip.clampFadeInMid(); }
            else                { clip.setDefaultFadeInMid(); }
        } else if (handle == 1 && clip.hasFadeOut()) {
            const float mGFrac = juce::jlimit(0.0f, 1.0f, clip.fadeOutMidGain / std::max(1.0e-4f, clip.fadeOutTopGain));
            applyTop6(clip.fadeOutTopGain);
            int v = std::min(clip.fadeOutEndBase, newLenSamples);        // may reach the outer edge -> collapse
            if (clip.hasFadeIn())                                        // never cross the fade-in
                v = std::max(v, std::min(clip.fadeOutEndBase - 1, clip.fadeInEndBase + g));
            clip.fadeOutStartBase = std::max(0, v);                      // base offsets are non-negative
            // Same guard as the fade-in: reseed the ∩ (0.707T) bulge rather than clamp a sagging mid.
            if (mGFrac >= 0.5f) { clip.fadeOutMidGain = mGFrac * clip.fadeOutTopGain; clip.clampFadeOutMid(); }
            else                { clip.setDefaultFadeOutMid(); }
        }
        // A completion dragged back to (or within a sliver of) its outer edge is a rest, not a fade:
        // snap it fully collapsed so the length dot pins to the corner and can never be left detached
        // mid-line at the edge, draggable up/down (a fade-out can only reach len-1 -> a 1-sample sliver).
        clip.collapseTinyFades();
        if (trackIndex < trackLanes.size() && trackLanes[trackIndex])
            trackLanes[trackIndex]->getWaveformComponent()->repaint();
        if (fadeDotOverlay) fadeDotOverlay->repaint();
        refreshClipEditResetBar();
        if (!isDragging)
            rebuildPlayerTracks();
        return;
    }

    // action 0 = set a fade's LENGTH (from the dot's X) and, when newTopGainMilli >= 0, its TOP gain
    // (from the dot's Y — the dot is now draggable in both axes). A manual length-drag also resets
    // the dragged fade's EDGE gain to 0, turning a cut-through continuation back into a clean edge
    // fade. The DRAGGED handle wins any overlap; the OTHER one yields. When the other fade is present
    // keep a min gap so their two dots never collide; a LONE fade may span the whole clip (its dot
    // sits on the edge and the opposite rest dot hides — fadeHandleVisible).
    const int gap = clip.fadeDotGapSamples();
    const int off = clip.dataSrcOffset;   // base offset of the window's left edge
    auto applyTop = [&](float& topG) {
        if (newTopGainMilli >= 0) topG = juce::jlimit(0.0f, 1.0f, newTopGainMilli / 1000.0f);
    };
    clip.fadeInRigid = false; clip.fadeInOffset = 0; clip.fadeOutRigid = false; clip.fadeOutOffset = 0;
    // The dragged length is in VISIBLE samples; the fade-in anchors to the window's LEFT edge (base
    // `off`) and the fade-out to its RIGHT edge (base off+len), so authoring on a trimmed clip still
    // places the fade at the current edge. The other fade's current visible length keeps them apart.
    if (handle == 0) {
        applyTop(clip.fadeInTopGain);
        const int curFo = clip.hasFadeOut() ? juce::jlimit(0, len, (off + len) - clip.fadeOutStartBase) : 0;
        const int hi = (curFo > 0) ? std::max(0, len - gap) : len;
        const int fi = juce::jlimit(0, hi, newLenSamples);
        clip.fadeInStartBase = off;
        clip.fadeInEndBase   = off + fi;
        if (curFo > 0 && fi + curFo > len - gap)                       // push the fade-out in if crossing
            clip.fadeOutStartBase = off + len - std::max(0, len - gap - fi);
    } else if (handle == 1) {
        applyTop(clip.fadeOutTopGain);
        const int curFi = clip.hasFadeIn() ? juce::jlimit(0, len, clip.fadeInEndBase - off) : 0;
        const int hi = (curFi > 0) ? std::max(0, len - gap) : len;
        const int fo = juce::jlimit(0, hi, newLenSamples);
        clip.fadeOutEndBase   = off + len;
        clip.fadeOutStartBase = off + len - fo;
        if (curFi > 0 && curFi + fo > len - gap)                       // push the fade-in in if crossing
            clip.fadeInEndBase = off + std::max(0, len - gap - fo);
    }
    // A collapsed / sub-pixel fade carries no top gain: reset it to a clean rest so a held partial value
    // never scales the clip and its dot can't float detached at the edge (off == dataSrcOffset here).
    clip.collapseTinyFades();
    // Seed the dragged (being-created) fade's mid at center (default curve); keep the other fade's valid.
    if (handle == 0) { if (clip.hasFadeIn())  clip.setDefaultFadeInMid();  if (clip.hasFadeOut()) clip.clampFadeOutMid(); }
    else             { if (clip.hasFadeOut()) clip.setDefaultFadeOutMid(); if (clip.hasFadeIn())  clip.clampFadeInMid(); }

    if (trackIndex < trackLanes.size() && trackLanes[trackIndex])
        trackLanes[trackIndex]->getWaveformComponent()->repaint();
    if (fadeDotOverlay) fadeDotOverlay->repaint();

    refreshClipEditResetBar();  // chip appears once a fade exists, hides when both are back to zero

    // Only rebuild player buffers on a completed gesture (not every drag frame).
    if (!isDragging)
        rebuildPlayerTracks();
}
