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

// Capture the editing clip's pre-change fade lengths onto the local undo stack. The FIRST
// such step of a session also pushes ONE global barrier (the pre-entry whole-state snapshot)
// so the entire session is a single app-wide undo step after exiting. Mirrors pushEnvelopeUndoStep.
void MainComponent::pushFadeUndoStep() {
    if (!isFadeEditing()) return;
    if (fadeEditTrack >= static_cast<int>(tracks.size())
        || fadeEditClipIdx < 0
        || fadeEditClipIdx >= static_cast<int>(tracks[fadeEditTrack].clips.size()))
        return;

    if (!fadeBarrierPushed) {
        undoStack.push_back(fadeEntrySnapshot);
        redoStack.clear();
        if (undoStack.size() > MAX_UNDO_LEVELS) undoStack.erase(undoStack.begin());
        fadeBarrierPushed = true;
    }

    const auto& clip = tracks[fadeEditTrack].clips[fadeEditClipIdx];
    fadeUndoStack.push_back({ clip.fadeInStartBase,  clip.fadeInEndBase,  clip.fadeInMidBase,  clip.fadeInMidGain,  clip.fadeInTopGain,
                              clip.fadeOutStartBase, clip.fadeOutEndBase, clip.fadeOutMidBase, clip.fadeOutMidGain, clip.fadeOutTopGain });
    fadeRedoStack.clear();
    if (fadeUndoStack.size() > MAX_UNDO_LEVELS) fadeUndoStack.erase(fadeUndoStack.begin());
}

void MainComponent::fadeUndo() {
    if (!isFadeEditing() || fadeUndoStack.empty()) {
        if (statusLabel) {
            statusLabel->setText("Nothing to undo", juce::dontSendNotification);
            statusLabel->setColour(juce::Label::textColourId, DAWColors::textDim);
        }
        return;
    }
    if (fadeEditTrack >= static_cast<int>(tracks.size())
        || fadeEditClipIdx >= static_cast<int>(tracks[fadeEditTrack].clips.size())) return;
    auto& clip = tracks[fadeEditTrack].clips[fadeEditClipIdx];
    fadeRedoStack.push_back({ clip.fadeInStartBase,  clip.fadeInEndBase,  clip.fadeInMidBase,  clip.fadeInMidGain,  clip.fadeInTopGain,
                              clip.fadeOutStartBase, clip.fadeOutEndBase, clip.fadeOutMidBase, clip.fadeOutMidGain, clip.fadeOutTopGain });
    auto s = fadeUndoStack.back();
    fadeUndoStack.pop_back();
    clip.fadeInStartBase  = s.fadeInStartBase;  clip.fadeInEndBase  = s.fadeInEndBase;  clip.fadeInMidBase  = s.fadeInMidBase;  clip.fadeInMidGain  = s.fadeInMidGain;  clip.fadeInTopGain  = s.fadeInTopGain;
    clip.fadeOutStartBase = s.fadeOutStartBase; clip.fadeOutEndBase = s.fadeOutEndBase; clip.fadeOutMidBase = s.fadeOutMidBase; clip.fadeOutMidGain = s.fadeOutMidGain; clip.fadeOutTopGain = s.fadeOutTopGain;
    clip.collapseTinyFades();   // a restored snapshot must never re-materialize a sub-8px slanted sliver
    if (auto* w = fadeEditWaveform()) w->repaint();
    if (fadeDotOverlay) fadeDotOverlay->repaint();
    rebuildPlayerTracks();
    refreshClipEditResetBar();
    if (statusLabel) {
        statusLabel->setText("Undo (fades)", juce::dontSendNotification);
        statusLabel->setColour(juce::Label::textColourId, getAccentColor());
    }
}

void MainComponent::fadeRedo() {
    if (!isFadeEditing() || fadeRedoStack.empty()) {
        if (statusLabel) {
            statusLabel->setText("Nothing to redo", juce::dontSendNotification);
            statusLabel->setColour(juce::Label::textColourId, DAWColors::textDim);
        }
        return;
    }
    if (fadeEditTrack >= static_cast<int>(tracks.size())
        || fadeEditClipIdx >= static_cast<int>(tracks[fadeEditTrack].clips.size())) return;
    auto& clip = tracks[fadeEditTrack].clips[fadeEditClipIdx];
    fadeUndoStack.push_back({ clip.fadeInStartBase,  clip.fadeInEndBase,  clip.fadeInMidBase,  clip.fadeInMidGain,  clip.fadeInTopGain,
                              clip.fadeOutStartBase, clip.fadeOutEndBase, clip.fadeOutMidBase, clip.fadeOutMidGain, clip.fadeOutTopGain });
    auto s = fadeRedoStack.back();
    fadeRedoStack.pop_back();
    clip.fadeInStartBase  = s.fadeInStartBase;  clip.fadeInEndBase  = s.fadeInEndBase;  clip.fadeInMidBase  = s.fadeInMidBase;  clip.fadeInMidGain  = s.fadeInMidGain;  clip.fadeInTopGain  = s.fadeInTopGain;
    clip.fadeOutStartBase = s.fadeOutStartBase; clip.fadeOutEndBase = s.fadeOutEndBase; clip.fadeOutMidBase = s.fadeOutMidBase; clip.fadeOutMidGain = s.fadeOutMidGain; clip.fadeOutTopGain = s.fadeOutTopGain;
    clip.collapseTinyFades();   // a restored snapshot must never re-materialize a sub-8px slanted sliver
    if (auto* w = fadeEditWaveform()) w->repaint();
    if (fadeDotOverlay) fadeDotOverlay->repaint();
    rebuildPlayerTracks();
    refreshClipEditResetBar();
    if (statusLabel) {
        statusLabel->setText("Redo (fades)", juce::dontSendNotification);
        statusLabel->setColour(juce::Label::textColourId, getAccentColor());
    }
}

AudioClip MainComponent::makeClipFragment(const AudioClip& parent, int startSample,
                                          int length, int newStartPosition) {
    AudioClip frag = parent;             // inherit metadata (effects, fades, name, etc.)
    frag.clipId = makeClipId();          // new clip born from a split
    frag.audioFileId.clear();            // fresh audio sidecar files (don't share parent's)

    auto sliceVisible = [startSample, length](const std::vector<float>& src) {
        std::vector<float> out;
        if (src.empty() || startSample < 0 || length <= 0) return out;
        const int s = std::min(startSample, static_cast<int>(src.size()));
        const int e = std::min(startSample + length, static_cast<int>(src.size()));
        if (e > s) out.assign(src.begin() + s, src.begin() + e);
        return out;
    };

    // Slice ONLY the visible buffer. Keep the parent's FULL originalData /
    // instrumentData (inherited via `frag = parent`) and advance the trim window
    // so the fragment stays a correct window into the original recording — same
    // approach as onSplitAtPlayhead. This preserves the chop: the fragment shows
    // the right audio, can re-convert/un-trim, and never resets its cut-down field.
    // startSample is a base-`data` offset, so the new window starts dataSrcOffset
    // + startSample samples into the (unchanged, full) originalData.
    frag.data = sliceVisible(parent.data);
    frag.dataSrcOffset = parent.dataSrcOffset + std::max(0, startSample);
    frag.startPosition = newStartPosition;
    frag.color = customAccentColor;

    // A cut keeps each fade ONLY on the piece that owns its gain-0 corner (fade-in -> the LEFT piece,
    // whose left corner is silence; fade-out -> the RIGHT piece, whose right corner is silence). The
    // OTHER (secondary) piece drops the fade entirely. On the keeping piece, if the inner end (the top
    // dot) is off-screen we BAKE it to the clip edge, reproducing the visible head EXACTLY (a parabola
    // is fixed by start+mid+edge, so reading the edge + midpoint gains off the carried curve leaves the
    // taper byte-identical -> no shift, sounds the same) and giving a complete in-window fade.
    frag.fadeInOffset = 0; frag.fadeOutOffset = 0; frag.fadeInRigid = false; frag.fadeOutRigid = false;
    {
        const int fEnd = frag.dataSrcOffset + static_cast<int>(frag.data.size());
        if (frag.hasFadeIn()) {
            if (frag.fadeInStartBase < frag.dataSrcOffset) {           // SECONDARY (gain-0 start off-screen)
                frag.fadeInStartBase = frag.fadeInEndBase = frag.dataSrcOffset;   // drop the fade-in
                frag.fadeInTopGain = 1.0f; frag.fadeInMidGain = 0.0f;
            } else if (frag.fadeInEndBase > fEnd) {                    // PRIMARY, completion off-screen -> bake
                const float edgeG = frag.fadeInGainAt(static_cast<int>(frag.data.size()) - 1);
                const int   midB  = (frag.fadeInStartBase + fEnd) / 2;
                const float midG  = frag.fadeInGainAt(midB - frag.dataSrcOffset);
                frag.fadeInEndBase = fEnd; frag.fadeInTopGain = juce::jlimit(0.0f, 1.0f, edgeG);
                frag.fadeInMidGain = midG; frag.clampFadeInMid();
            } else { frag.clampFadeInMid(); }
        }
        if (frag.hasFadeOut()) {
            if (frag.fadeOutEndBase > fEnd) {                          // SECONDARY (gain-0 end off-screen)
                frag.fadeOutStartBase = frag.fadeOutEndBase = fEnd;    // drop the fade-out
                frag.fadeOutTopGain = 1.0f; frag.fadeOutMidGain = 0.0f;
            } else if (frag.fadeOutStartBase < frag.dataSrcOffset) {   // PRIMARY, inner start off-screen -> bake
                const float edgeG = frag.fadeOutGainAt(0);
                const int   midB  = (frag.dataSrcOffset + frag.fadeOutEndBase) / 2;
                const float midG  = frag.fadeOutGainAt(midB - frag.dataSrcOffset);
                frag.fadeOutStartBase = frag.dataSrcOffset; frag.fadeOutTopGain = juce::jlimit(0.0f, 1.0f, edgeG);
                frag.fadeOutMidGain = midG; frag.clampFadeOutMid();
            } else { frag.clampFadeOutMid(); }
        }
    }
    // A cut can leave a fragment with a sub-pixel (1-sample) fade + a stale top gain: snap it to a clean
    // rest so the fragment never shows a detached, up/down-draggable top dot at its edge.
    frag.collapseTinyFades();

    // The wet FX (fxLeft/fxRight/fxDisplay) and HQ time-stretch (speedData) are caches
    // keyed to the clip's audio and are RENDER-length (rendered on the post-stretch
    // buffer). Slice them over the render-domain window that matches the base
    // [startSample, startSample+length) data slice and revalidate their keys, so a split
    // is a CLEAN CUT: each half keeps the parent's exact wet/stretched audio chopped at
    // the cut frame — no async re-render and no waveform shift. (reapplyClipPostProcessing
    // then no-ops; it stays as a fallback that rebuilds if a slice didn't line up.)
    const double rs = static_cast<double>(parent.renderScale());          // base -> render
    const int renderStart  = std::max(0, static_cast<int>(std::lround(startSample * rs)));
    const int fragRenderLen = frag.getRenderLength();                     // exact target length
    auto sliceRender = [&](const std::vector<float>& src) {
        std::vector<float> out;
        if (src.empty() || fragRenderLen <= 0) return out;
        const int s = std::min(renderStart, static_cast<int>(src.size()));
        const int e = std::min(s + fragRenderLen, static_cast<int>(src.size()));
        if (e > s) out.assign(src.begin() + s, src.begin() + e);
        out.resize(static_cast<size_t>(fragRenderLen), 0.0f);            // exact length despite rounding
        return out;
    };

    // Stretch buffer first (fxKey folds in speedIsHQ, so it must be set before fxRenderedKey).
    // Slice whatever CONSISTENT buffer the parent plays right now — HQ or the cheap pre-warm
    // resample — carrying speedIsHQ verbatim. Inheriting the exact state (not just an HQ one)
    // matters: if the fragment restarted from nothing, reapplyClipPostProcessing would kick an
    // HQ stretch whose landing flips speedIsHQ -> new fxKey -> full wet re-render, visibly
    // reshaping both halves seconds after the cut (the "waveform wiggle on split" bug).
    if (!parent.isSpeedNormal() && parent.isSpeedBufferCurrent()) {
        frag.speedData         = sliceRender(parent.speedData);
        frag.speedCacheBaseLen = static_cast<int>(frag.data.size());
        frag.speedCacheSpeed   = frag.playbackSpeed;
        frag.speedIsHQ         = parent.speedIsHQ;
        frag.speedCacheDataFP  = frag.dataFingerprint();
    } else {
        frag.invalidateSpeedBuffer();
    }

    // Wet: PREFER windowing from the inherited FULL-TAKE cache (fxSrc — carried over via
    // `frag = parent`, same take), so each half stays extend-ready (drag it back out and the
    // effects are already there, no re-render). Fall back to slicing the parent's window wet
    // (stretched, or no full-take cache yet) — that half re-renders on a later extend.
    if (frag.isSpeedNormal() && !frag.normalizeRequested && !frag.fxSrcLeft.empty()
        && frag.windowFxFromSrc(frag.dataSrcOffset, static_cast<int>(frag.data.size()))) {
        // fxSrc{L,R,Display} kept; fxLeft/fxRight/fxDisplay now windowed; fxRenderedKey current.
    } else if (parent.fxCurrent()) {
        frag.clearFxSrc();
        frag.fxLeft        = sliceRender(parent.fxLeft);
        frag.fxRight       = sliceRender(parent.fxRight);
        frag.fxDisplay     = sliceRender(parent.fxDisplay);
        frag.fxRenderedKey = frag.fxKey();   // current for the sliced data+speed -> no re-render
    } else {
        frag.clearFx();
        frag.clearFxSrc();
    }
    frag.clearFxPreview();                    // transient; never inherit an in-flight preview
    juce::Logger::writeToLog("[FXDiag] makeClipFragment parent=" + juce::String((juce::int64)parent.clipId) +
        " frag=" + juce::String((juce::int64)frag.clipId) +
        " parentFxCurrent=" + juce::String((int)parent.fxCurrent()) +
        " parentHQ=" + juce::String((int)parent.isSpeedBufferHQCurrent()) +
        " fragFxCurrent=" + juce::String((int)frag.fxCurrent()) +
        " fragHQ=" + juce::String((int)frag.isSpeedBufferHQCurrent()) +
        " fragFxKey=" + juce::String((juce::int64)frag.fxKey()) +
        " fragRenderedKey=" + juce::String((juce::int64)frag.fxRenderedKey) +
        " fxLeft=" + juce::String((int)frag.fxLeft.size()) +
        " renderLen=" + juce::String(frag.getRenderLength()));

    // A fragment must never inherit an in-flight conversion flag: the parent's
    // job was cancelled and this fragment has a brand-new id with no job, so
    // leaving Queued/Processing here would spin the overlay forever. Done/None/
    // Error carry through (a Done fragment keeps its sliced cache so it can
    // short-circuit as a cache hit when re-driven through conversion).
    if (frag.instrumentProcessingState == AudioClip::InstrumentProcessingState::Queued ||
        frag.instrumentProcessingState == AudioClip::InstrumentProcessingState::Processing) {
        frag.instrumentProcessingState = AudioClip::InstrumentProcessingState::None;
    }
    return frag;
}

// Full-window layer that paints the WHOLE fade editor (ramp/line + handle dots) on top of
// everything. It draws in the fade-edited waveform's coordinate space (via a translation transform),
// so a fade on a clip jammed against the track-controls column renders fully OVER the controls
// instead of being clipped by the lane viewport. Purely visual; dots are grabbed via the waveform.
void MainComponent::FadeDotOverlay::paint(juce::Graphics& g) {
    if (!owner.isFadeEditing()) return;
    auto* wf = owner.fadeEditWaveform();
    if (!wf || !wf->isShowing()) return;
    const int t = owner.fadeEditTrack, ci = owner.fadeEditClipIdx;
    if (t < 0 || t >= static_cast<int>(owner.tracks.size())) return;
    if (ci < 0 || ci >= static_cast<int>(owner.tracks[t].clips.size())) return;
    const auto& clip = owner.tracks[t].clips[ci];

    // Map the waveform's local coords into this overlay's: a dot computed at waveform coords lands at
    // the correct window position (accounting for scroll + the viewport offset). The overlay spans the
    // FULL window (so grabs work over the menu — see hitTest), but its PAINT is clipped to the timeline
    // column below so the fade never draws over the track-controls menu.
    const juce::Point<float> origin = getLocalPoint(wf, juce::Point<float>(0.0f, 0.0f));
    g.saveState();
    // Clip fade rendering to the VISIBLE clip-content region (window coords, set BEFORE the transform so
    // it stays a fixed rect): the fade is PART of the clip, so it sits BEHIND the track-controls menu on
    // the left and BEHIND the vertical scrollbar on the right, never spilling over either.
    //   Right: viewport left + content width (getMaximumVisibleWidth excludes the vertical scrollbar).
    //   Left:  the menu boundary normally; EXCEPTION — when the timeline is scrolled fully left, a clip at
    //          the 0s mark may overhang the menu by a dot radius so its fade-in dot shows in full, in
    //          front. Any horizontal scroll pushes that content back UNDER the menu, so it clips behind.
    //   Top/Bottom: the lane region, so a clip scrolled up ducks BEHIND the top bar (transport +
    //          ruler); a track-1 clip may sit in front of the ruler until scrolled (the top grace).
    g.reduceClipRegion(owner.timelineOverlayBand(static_cast<int>(kFadeHandleR) + 2));
    g.addTransform(juce::AffineTransform::translation(origin.x, origin.y));
    wf->drawFade(g, clip, ci, 1.0f);   // ramp/fill/rest-lines + the handle dots, all on top
    g.restoreState();
}

// Only intercept a point that falls within a visible fade dot's grab radius; everywhere else the
// overlay is pass-through (so the track-controls menu and normal clip interaction are untouched).
// Because this layer spans the FULL window, a dot's grab circle is honored on ALL sides — including
// the part that overlaps the menu — giving the same leftward grab grace next to the menu as anywhere
// else. The point is mapped back into the waveform's local space (inverse of paint's translation) and
// tested with the waveform's own hit-test so display and grab always agree.
bool MainComponent::FadeDotOverlay::hitTest(int x, int y) {
    if (!owner.isFadeEditing()) return false;
    auto* wf = owner.fadeEditWaveform();
    if (!wf || !wf->isShowing()) return false;
    const int t = owner.fadeEditTrack, ci = owner.fadeEditClipIdx;
    if (t < 0 || t >= static_cast<int>(owner.tracks.size())) return false;
    if (ci < 0 || ci >= static_cast<int>(owner.tracks[t].clips.size())) return false;
    const juce::Point<float> origin = getLocalPoint(wf, juce::Point<float>(0.0f, 0.0f));
    const int xw = static_cast<int>(std::lround(x - origin.x));
    const int yw = static_cast<int>(std::lround(y - origin.y));
    return wf->getFadeHandleAtPosition(xw, yw, ci) >= 0;
}

// Forward the grab gesture to the fade-edited waveform (which owns all the drag logic). NO bounds gate
// here — hitTest already confirmed the press is on a dot, and a negative waveform-local x (a dot grabbed
// from over the menu) is fine because the waveform grabs by DISTANCE to the dot, not by bounds. Once
// mouseDown fires, JUCE captures the gesture on this overlay, so drags into/out of the menu keep working.
void MainComponent::FadeDotOverlay::mouseDown(const juce::MouseEvent& e) {
    if (auto* wf = owner.fadeEditWaveform())
        if (wf->isShowing()) wf->mouseDown(e.getEventRelativeTo(wf));
}

void MainComponent::FadeDotOverlay::mouseDrag(const juce::MouseEvent& e) {
    if (auto* wf = owner.fadeEditWaveform())
        if (wf->isShowing()) wf->mouseDrag(e.getEventRelativeTo(wf));
}

void MainComponent::FadeDotOverlay::mouseUp(const juce::MouseEvent& e) {
    if (auto* wf = owner.fadeEditWaveform())
        if (wf->isShowing()) wf->mouseUp(e.getEventRelativeTo(wf));
}

// Hover parity: only reaches here within a dot's grab radius (hitTest), so the dot highlights the same
// whether the cursor is on the lane side or the menu side of it.
void MainComponent::FadeDotOverlay::mouseMove(const juce::MouseEvent& e) {
    if (auto* wf = owner.fadeEditWaveform())
        if (wf->isShowing()) wf->mouseMove(e.getEventRelativeTo(wf));
}
