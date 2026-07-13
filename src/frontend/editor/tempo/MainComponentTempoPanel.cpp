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

// ===== TempoPanel implementation (styled like EffectsPanel) =====

void MainComponent::TempoPanel::paint(juce::Graphics& g) {
    auto bounds = getLocalBounds().toFloat();

    // Same chrome recipe as EffectsPanel::paint.
    g.setColour(DAWColors::panel);
    g.fillRoundedRectangle(bounds, 10.0f);
    g.setColour(juce::Colour(0x10000000));
    g.fillRoundedRectangle(bounds.reduced(1, 1), 9.0f);
    g.setColour(DAWColors::border.withAlpha(0.6f));
    g.drawRoundedRectangle(bounds.reduced(0.5f, 0.5f), 10.0f, 1.0f);

    // Close (X) button, top-left, with border box — matches EffectsPanel.
    float iconSize = 22.0f;
    float iconY = bounds.getY() + 9;
    float closeButtonX = bounds.getX() + 10;
    closeButtonBounds = juce::Rectangle<float>(closeButtonX, iconY, iconSize, iconSize);
    g.setColour(DAWColors::border.withAlpha(0.5f));
    g.drawRoundedRectangle(closeButtonBounds, 4.0f, 1.0f);
    if (closeButtonHovered) {
        g.setColour(DAWColors::buttonHover);
        g.fillRoundedRectangle(closeButtonBounds, 4.0f);
    }
    g.setColour(closeButtonHovered ? DAWColors::text : DAWColors::textDim);
    float xPad = 6.0f;
    g.drawLine(closeButtonX + xPad, iconY + xPad,
               closeButtonX + iconSize - xPad, iconY + iconSize - xPad, 1.5f);
    g.drawLine(closeButtonX + xPad, iconY + iconSize - xPad,
               closeButtonX + iconSize - xPad, iconY + xPad, 1.5f);

    // Copy button (next to close) — same recipe/positions as EffectsPanel::paint.
    {
        copyButtonBounds = juce::Rectangle<float>(bounds.getX() + 40, iconY, iconSize, iconSize);
        g.setColour(DAWColors::border.withAlpha(0.5f));
        g.drawRoundedRectangle(copyButtonBounds, 4.0f, 1.0f);
        if (copyButtonHovered) {
            g.setColour(DAWColors::buttonHover);
            g.fillRoundedRectangle(copyButtonBounds, 4.0f);
        }
        EffectsPanel::drawCopyGlyph(g, copyButtonBounds,
                                    copyButtonHovered ? DAWColors::text : DAWColors::textDim);
    }

    // Paste button (next to copy) — dimmed when the tempo clipboard is empty.
    {
        pasteButtonBounds = juce::Rectangle<float>(bounds.getX() + 70, iconY, iconSize, iconSize);
        g.setColour(DAWColors::border.withAlpha(0.5f));
        g.drawRoundedRectangle(pasteButtonBounds, 4.0f, 1.0f);
        if (pasteButtonHovered) {
            g.setColour(DAWColors::buttonHover);
            g.fillRoundedRectangle(pasteButtonBounds, 4.0f);
        }
        bool hasTempo = owner.tempoClipboardRatio >= 0.0f;
        juce::Colour pasteColor = pasteButtonHovered && hasTempo ? DAWColors::text
                                  : hasTempo ? DAWColors::textDim
                                  : DAWColors::textDim.withAlpha(0.3f);
        EffectsPanel::drawPasteGlyph(g, pasteButtonBounds, pasteColor);
    }

    // Reset (redo) button, top-right — snaps the clip back to its base (1x) tempo.
    {
        resetButtonBounds = juce::Rectangle<float>(bounds.getRight() - 10 - iconSize, iconY, iconSize, iconSize);
        g.setColour(DAWColors::border.withAlpha(0.5f));
        g.drawRoundedRectangle(resetButtonBounds, 4.0f, 1.0f);
        if (resetButtonHovered) {
            g.setColour(DAWColors::buttonHover);
            g.fillRoundedRectangle(resetButtonBounds, 4.0f);
        }
        EffectsPanel::drawResetGlyph(g, resetButtonBounds,
                                     resetButtonHovered ? DAWColors::text : DAWColors::textDim);
    }

    // Centered title + clip-name subtitle + separator.
    g.setColour(DAWColors::text);
    g.setFont(juce::FontOptions().withHeight(15.0f).withStyle("bold"));
    g.drawText("Tempo", bounds.getX(), bounds.getY() + 8,
               bounds.getWidth(), 20, juce::Justification::centred);

    if (clipName.isNotEmpty()) {
        g.setColour(DAWColors::textDim);
        g.setFont(juce::FontOptions().withHeight(11.0f));
        g.drawText(clipName, bounds.getX(), bounds.getY() + 26,
                   bounds.getWidth(), 14, juce::Justification::centred);
    }

    g.setColour(DAWColors::border.withAlpha(0.4f));
    g.drawLine(bounds.getX() + 12, bounds.getY() + 44,
               bounds.getRight() - 12, bounds.getY() + 44, 1.0f);

    // Caption: the base reference (the BPM at which the clip plays 1x).
    g.setColour(DAWColors::textDim);
    g.setFont(juce::FontOptions().withHeight(11.0f));
    g.drawText(juce::String(juce::roundToInt(baseTempo)) + " BPM = base (1x)",
               bounds.getX() + 14, bounds.getBottom() - 20, bounds.getWidth() - 28, 14,
               juce::Justification::centredLeft);
}

void MainComponent::TempoPanel::resized() {
    if (!tempoSlider) return;
    auto area = getLocalBounds();
    area.removeFromTop(HEADER_HEIGHT + 6);
    area.removeFromBottom(22);   // caption row
    area.reduce(14, 0);
    tempoSlider->setBounds(area.removeFromTop(28));
}

void MainComponent::TempoPanel::showForClip(size_t trackIndex, int clipIndex, juce::Point<int> screenPos) {
    if (trackIndex >= owner.tracks.size() || clipIndex < 0 ||
        clipIndex >= static_cast<int>(owner.tracks[trackIndex].clips.size())) {
        return;
    }

    currentTrackIndex = trackIndex;
    currentClipIndex = clipIndex;
    const auto& clip = owner.tracks[trackIndex].clips[clipIndex];
    clipName = clip.name;
    baseTempo = clip.baseTempo;
    const float current = clip.clipTempo;

    // Styled BPM slider (same look as the effects sliders). Built fresh per clip so the
    // range/value match. Like the FX sliders, dragging resizes the clip live (cheap, 1:1)
    // and the heavy time-stretch/collision/player work commits on release.
    tempoSlider = std::make_unique<EffectSlider>("Tempo", baseTempo * 0.25f, baseTempo * 4.0f,
                                                 current, " BPM", owner.getAccentColor(), 0);
    tempoSlider->slider.setRange(baseTempo * 0.25, baseTempo * 4.0, 1.0);
    tempoSlider->slider.setSkewFactorFromMidPoint(baseTempo);
    tempoSlider->slider.setValue(current, juce::dontSendNotification);
    tempoSlider->slider.onDragStart   = [this] {
        sliderDragging = true; dragChangedTempo = false;
        // Float the clip on top of its neighbors while it stretches over them during the drag.
        owner.setTempoRaiseClip(currentTrackIndex, currentClipIndex);
    };
    // Release: if the drag actually moved the tempo, run the heavy tail once for the speed
    // already applied live (undo was pushed on the first live change). A no-op click does nothing.
    tempoSlider->slider.onDragEnd     = [this] {
        sliderDragging = false;
        if (dragChangedTempo) owner.commitClipTempo(currentTrackIndex, currentClipIndex);
        owner.setTempoRaiseClip(currentTrackIndex, -1);  // collisions resolved — no overlap left
    };
    tempoSlider->slider.onValueChange = [this] {
        const float v = static_cast<float>(tempoSlider->slider.getValue());
        if (sliderDragging) {
            // Push the single per-gesture undo right before the first real change (captures
            // the pre-drag state), then resize the clip live 1:1 on every tick.
            if (!dragChangedTempo) { owner.saveUndoState("Change clip tempo"); dragChangedTempo = true; }
            owner.setClipTempoLive(currentTrackIndex, currentClipIndex, v);
        } else {
            commit();  // textbox / keyboard / click / reset / paste — one-shot heavy edit
        }
    };
    addAndMakeVisible(tempoSlider.get());

    // Position: X centered on click, Y just below the clip's track (mirror EffectsPanel).
    auto localPos = owner.getLocalPoint(nullptr, screenPos);
    int x = localPos.x - PANEL_WIDTH / 2;
    int y;
    if (trackIndex < owner.trackLanes.size()) {
        auto trackScreenBottom = owner.trackLanes[trackIndex]->getScreenBounds().getBottom();
        auto localBottom = owner.getLocalPoint(nullptr, juce::Point<int>(0, trackScreenBottom));
        y = localBottom.y + 4;
    } else {
        y = localPos.y;
    }
    x = juce::jlimit(0, juce::jmax(0, owner.getWidth() - PANEL_WIDTH), x);
    y = juce::jlimit(0, juce::jmax(0, owner.getHeight() - PANEL_HEIGHT), y);

    setBounds(x, y, PANEL_WIDTH, PANEL_HEIGHT);
    // setBounds is a no-op (and skips resized()) when the bounds are unchanged — which
    // happens when reopening on the same clip. Lay out the freshly-built slider explicitly
    // so it always appears, not just on the first open.
    resized();

    visible = true;
    setVisible(true);
    toFront(false);

    juce::Desktop::getInstance().removeGlobalMouseListener(this);
    juce::Desktop::getInstance().addGlobalMouseListener(this);
}

void MainComponent::TempoPanel::hide() {
    juce::Desktop::getInstance().removeGlobalMouseListener(this);
    owner.setTempoRaiseClip(currentTrackIndex, -1);  // drop any raise if closed mid-gesture
    visible = false;
    setVisible(false);
}

// Apply the chosen tempo to the clip — the one heavy op (time-stretch + relayout +
// player rebuild + undo). Called only on release / commit, never on every drag frame.
void MainComponent::TempoPanel::commit() {
    if (!tempoSlider) return;
    owner.setClipTempo(currentTrackIndex, currentClipIndex,
                       static_cast<float>(tempoSlider->slider.getValue()), /*pushUndo=*/true);
}

// Header button actions. All three drive the slider via setValue(), which updates the BPM
// value box (EffectValueBox listens) and fires onValueChange -> commit() -> setClipTempo(),
// so undo / time-stretch / live playback / display all follow the existing edit path.
void MainComponent::TempoPanel::resetTempo() {
    if (!tempoSlider) return;
    tempoSlider->slider.setValue(baseTempo);  // back to the original 1x reference
}

void MainComponent::TempoPanel::copyTempo() {
    if (currentClipIndex < 0 || currentTrackIndex >= owner.tracks.size() ||
        currentClipIndex >= static_cast<int>(owner.tracks[currentTrackIndex].clips.size())) {
        return;
    }
    const auto& clip = owner.tracks[currentTrackIndex].clips[currentClipIndex];
    // Store the speed ratio (not absolute BPM) so pasting onto a clip with a different base
    // tempo reproduces the same stretch feel. For same-base clips this equals the BPM number.
    owner.tempoClipboardRatio = (clip.baseTempo > 1e-3f) ? clip.clipTempo / clip.baseTempo : 1.0f;
    repaint();  // un-dim the paste button
}

void MainComponent::TempoPanel::pasteTempo() {
    if (owner.tempoClipboardRatio < 0.0f || !tempoSlider) return;
    // setClipTempo() clamps to the 0.25x..4x range, so an out-of-range target is safe.
    tempoSlider->slider.setValue(baseTempo * owner.tempoClipboardRatio);
}

bool MainComponent::TempoPanel::hitTest(int x, int y) {
    return getLocalBounds().contains(x, y);
}

void MainComponent::TempoPanel::mouseDown(const juce::MouseEvent& e) {
    // Global-listener path: dismiss when the click lands outside the panel.
    const bool clickInsidePanel =
        e.eventComponent == this ||
        (e.eventComponent != nullptr && isParentOf(e.eventComponent));
    if (!clickInsidePanel) {
        if (e.mods.isRightButtonDown()) return;  // right-click opens the context menu
        owner.markTransientDismissed();  // first press only closes the panel (see buttonClicked)
        hide();
        return;
    }
    if (e.eventComponent != this) return;  // a child (the slider) will handle it
    if (closeButtonBounds.contains(e.position)) { hide(); return; }
    // Header buttons — checked before isDragging so they never start a panel drag.
    if (copyButtonBounds.contains(e.position))  { copyTempo();  return; }
    if (pasteButtonBounds.contains(e.position)) { pasteTempo(); return; }
    if (resetButtonBounds.contains(e.position)) { resetTempo(); return; }
    isDragging = true;
    // Anchor to the real desktop cursor (absolute, component-independent), NOT
    // e.getScreenPosition() — see mouseDrag for why.
    dragStartMouseScreen = juce::Desktop::getInstance().getMousePosition();
    dragStartPanelPos    = getBounds().getPosition();
}

void MainComponent::TempoPanel::mouseDrag(const juce::MouseEvent& e) {
    // Only move for drags that originated on the panel itself; during a slider drag
    // the global listener reports e.eventComponent == that child, so the panel stays put.
    if (isDragging && e.eventComponent == this) {
        // Drive from the REAL desktop cursor, not e.getScreenPosition(): this panel is a
        // global mouse listener, so this fires twice per event. Desktop::getMousePosition()
        // is absolute, so both deliveries compute the same target and the second is a no-op.
        auto delta = juce::Desktop::getInstance().getMousePosition() - dragStartMouseScreen;
        int newX = dragStartPanelPos.x + delta.x;
        int newY = dragStartPanelPos.y + delta.y;
        newX = juce::jlimit(0, juce::jmax(0, owner.getWidth()  - PANEL_WIDTH),  newX);
        newY = juce::jlimit(0, juce::jmax(0, owner.getHeight() - getHeight()), newY);
        setTopLeftPosition(newX, newY);
    }
}

void MainComponent::TempoPanel::mouseUp(const juce::MouseEvent&) {
    // Always clear the drag state so it can never get stuck "on" and hijack a
    // later slider/button interaction into moving the whole panel.
    isDragging = false;
}

void MainComponent::TempoPanel::mouseMove(const juce::MouseEvent& e) {
    bool wasClose = closeButtonHovered, wasCopy = copyButtonHovered,
         wasPaste = pasteButtonHovered, wasReset = resetButtonHovered;
    closeButtonHovered = closeButtonBounds.contains(e.position);
    copyButtonHovered  = copyButtonBounds.contains(e.position);
    pasteButtonHovered = pasteButtonBounds.contains(e.position);
    resetButtonHovered = resetButtonBounds.contains(e.position);
    if (wasClose != closeButtonHovered || wasCopy != copyButtonHovered ||
        wasPaste != pasteButtonHovered || wasReset != resetButtonHovered) {
        repaint();
    }
}

void MainComponent::TempoPanel::mouseExit(const juce::MouseEvent&) {
    if (closeButtonHovered || copyButtonHovered || pasteButtonHovered || resetButtonHovered) {
        closeButtonHovered = copyButtonHovered = pasteButtonHovered = resetButtonHovered = false;
        repaint();
    }
}

// Open the tempo panel for a clip (mirrors toggleEffectsPanel): switch clip if already
// open, otherwise hide the other panels first so they never overlap.
void MainComponent::showClipTempoPanel(size_t trackIndex, int clipIndex, juce::Point<int> screenPos) {
    if (!tempoPanel) return;
    if (tempoPanel->isVisible()) {
        tempoPanel->showForClip(trackIndex, clipIndex, screenPos);
    } else {
        if (effectsPanel && effectsPanel->isVisible()) effectsPanel->hide();
        if (settingsPanel && settingsPanel->isVisible()) settingsPanel->hide();
        if (shortcutsPanel && shortcutsPanel->isVisible()) shortcutsPanel->hide();
        tempoPanel->showForClip(trackIndex, clipIndex, screenPos);
    }
}
