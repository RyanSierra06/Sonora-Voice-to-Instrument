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

// ===== ClipResetBar: single "Clear" chip for the volume-envelope / fade editors =====
// True when the current clip+mode has something to clear (so the chip shows). Mirrors the
// per-axis predicates NoteResetBar uses, but for the whole-envelope / whole-fade state.
bool MainComponent::ClipResetBar::chipApplies() const {
    if (currentClipIndex < 0 || currentTrackIndex >= owner.tracks.size() ||
        currentClipIndex >= static_cast<int>(owner.tracks[currentTrackIndex].clips.size()))
        return false;
    const auto& clip = owner.tracks[currentTrackIndex].clips[currentClipIndex];
    switch (mode) {
        case Mode::Envelope: return clip.hasVolumeEnvelope() && !clip.isEnvelopeFlatUnity();
        case Mode::Fade:     return clip.hasFades();
    }
    return false;
}

juce::Rectangle<float> MainComponent::ClipResetBar::chipBounds() const {
    // The bar is sized exactly to the chip, so the pill fills the whole local area.
    return getLocalBounds().toFloat();
}

void MainComponent::ClipResetBar::paint(juce::Graphics& g) {
    // Clip to the visible clip band so the chip ducks behind the tracks menu / scrollbar with the clip.
    // topThroughRuler: it slides up behind the TRANSPORT bar through the ruler band (gradual), so a
    // tiny scroll doesn't instantly hide it.
    g.reduceClipRegion(owner.timelineOverlayBand(0, true).translated(-getX(), -getY()));
    const juce::Font labelFont(juce::FontOptions().withHeight(12.5f).withStyle("bold"));
    const auto b = chipBounds();
    // Single pill, drawn identically to a NoteResetBar chip so it reads as the same control.
    g.setColour(juce::Colours::black.withAlpha(0.45f));
    g.fillRoundedRectangle(b.translated(0.0f, 1.0f), 7.0f);
    g.setColour((hovered ? DAWColors::buttonHover : DAWColors::panel).withAlpha(0.98f));
    g.fillRoundedRectangle(b, 7.0f);
    g.setColour(DAWColors::border.withAlpha(0.7f));
    g.drawRoundedRectangle(b.reduced(0.5f, 0.5f), 7.0f, 1.0f);

    const juce::Colour fg = hovered ? owner.getAccentColor() : DAWColors::text;
    const float glyph = 20.0f;
    juce::Rectangle<float> glyphBox(b.getX() + 5.0f, b.getCentreY() - glyph * 0.5f, glyph, glyph);
    EffectsPanel::drawResetGlyph(g, glyphBox, fg);

    g.setColour(fg);
    g.setFont(labelFont);
    g.drawText("Clear", b.withTrimmedLeft(26.0f).withTrimmedRight(6.0f),
               juce::Justification::centredLeft, false);
}

void MainComponent::ClipResetBar::mouseMove(const juce::MouseEvent& e) {
    const bool h = chipBounds().contains(e.position);
    if (h != hovered) { hovered = h; repaint(); }
}

void MainComponent::ClipResetBar::mouseDown(const juce::MouseEvent& e) {
    if (!chipBounds().contains(e.position)) return;
    // Revert to the editor's default and stay editing; the chip then drops out on refresh.
    switch (mode) {
        case Mode::Envelope: owner.resetEnvelopeInEditor(currentTrackIndex, currentClipIndex); break;
        case Mode::Fade:     owner.clearFades(currentTrackIndex, currentClipIndex);            break;
    }
    refresh();
}

bool MainComponent::ClipResetBar::hitTest(int x, int y) {
    return getLocalBounds().contains(x, y)
        && owner.timelineOverlayBand(0, true).contains(x + getX(), y + getY());
}

void MainComponent::ClipResetBar::show(Mode m, size_t trackIndex, int clipIndex) {
    if (trackIndex >= owner.tracks.size() || clipIndex < 0 ||
        clipIndex >= static_cast<int>(owner.tracks[trackIndex].clips.size())) { hide(); return; }
    mode = m;
    currentTrackIndex = trackIndex;
    currentClipIndex = clipIndex;
    if (!chipApplies()) { hide(); return; }  // nothing to clear → stay hidden

    const juce::Font labelFont(juce::FontOptions().withHeight(12.5f).withStyle("bold"));
    const float textW = juce::GlyphArrangement::getStringWidth(labelFont, juce::String("Clear"));
    const int totalW = static_cast<int>(std::ceil(26.0f + textW + 12.0f));  // glyph + text + right pad

    // Right-align the chip to the clip's right edge and grow LEFTWARD, floating just above the clip's
    // top edge. Bounds stay CLIP-ANCHORED (no menu/scrollbar/lane clamp) — paint()/hitTest() clip to
    // timelineOverlayBand so the chip tracks the clip and ducks behind the tracks menu / scrollbar /
    // ruler with it (with a track-1 grace in front of the ruler).
    const int rightEdge = owner.clipRightEdgeX(trackIndex, clipIndex);
    // Bound the chip's LEFT edge by the clip's left edge so a right-aligned chip never draws past it.
    int x = juce::jmax(owner.clipLeftEdgeX(trackIndex, clipIndex), rightEdge - totalW);
    int y = owner.getHeight() / 2;
    if (trackIndex < owner.trackLanes.size() && owner.trackLanes[trackIndex]) {
        if (auto* wf = owner.trackLanes[trackIndex]->getWaveformComponent()) {
            const auto tr = owner.getLocalPoint(wf, juce::Point<int>(0, 0));  // clip top in owner space
            const int GAP = 3;
            y = tr.y + 2 - BAR_HEIGHT - GAP;   // just above the clip's top edge
        }
    }
    setBounds(x, y, totalW, BAR_HEIGHT);
    shown = true;
    setVisible(true);
    toFront(false);  // above the dimming PlayheadOverlay so clicks reach the chip
    repaint();
}

void MainComponent::ClipResetBar::hide() {
    shown = false;
    hovered = false;
    setVisible(false);
}

void MainComponent::ClipResetBar::refresh() {
    // Re-evaluate visibility against the current state, re-anchoring to the same clip+mode.
    if (currentClipIndex >= 0) show(mode, currentTrackIndex, currentClipIndex);
}

void MainComponent::showClipEditResetBar(ClipResetBar::Mode mode, size_t trackIndex, int clipIndex) {
    if (clipResetBar) clipResetBar->show(mode, trackIndex, clipIndex);
}

void MainComponent::hideClipEditResetBar() {
    if (clipResetBar) clipResetBar->hide();
}

void MainComponent::refreshClipEditResetBar() {
    if (clipResetBar) clipResetBar->refresh();
}
