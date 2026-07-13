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

// ==================== InstrumentPickerPanel (non-modal instrument selector) ====================
// Behaves like EffectsPanel: non-modal, floats while the track area scrolls, and closes
// only on a click off of it. A juce::ListBox supplies the internal scrolling.
MainComponent::InstrumentPickerPanel::InstrumentPickerPanel(MainComponent& parent) : owner(parent) {
    setOpaque(false);
    setInterceptsMouseClicks(true, true);
    accentColor = owner.getAccentColor();

    buildRows();

    list.setModel(this);
    list.setRowHeight(32);
    list.setColour(juce::ListBox::backgroundColourId, juce::Colours::transparentBlack);
    list.setColour(juce::ListBox::outlineColourId, juce::Colours::transparentBlack);
    list.getViewport()->setScrollBarThickness(8);
    list.getVerticalScrollBar().setColour(juce::ScrollBar::thumbColourId, accentColor.withAlpha(0.5f));
    list.getVerticalScrollBar().setColour(juce::ScrollBar::trackColourId, juce::Colours::transparentBlack);
    addAndMakeVisible(list);
}

MainComponent::InstrumentPickerPanel::~InstrumentPickerPanel() {
    juce::Desktop::getInstance().removeGlobalMouseListener(this);
}

void MainComponent::InstrumentPickerPanel::buildRows() {
    rows.clear();
    // Flatten the shared catalog into header + item rows.
    for (const auto& section : instrumentCatalog()) {
        rows.push_back({ true, section.heading, {} });
        for (const auto& entry : section.entries)
            rows.push_back({ false, entry.label, entry.key });
    }
    // User instruments appended at the bottom, only when any exist.
    const InstrumentSection custom = customInstrumentSection();
    if (!custom.entries.empty()) {
        rows.push_back({ true, custom.heading, {} });
        for (const auto& entry : custom.entries)
            rows.push_back({ false, entry.label, entry.key });
    }
}

void MainComponent::InstrumentPickerPanel::applyWindowBounds() {
    // Fixed region: left column, shifted up so it overlaps part of the TIME bar and leaves a
    // gap at the bottom (floats centered in the track area rather than hugging the bottom).
    const int x = 8;
    const int y = TRANSPORT_HEIGHT + TIMELINE_HEIGHT - 16;   // overlap ~16px of the timeline ruler
    const int w = 300;
    const int h = juce::jmax(0, owner.getHeight() - y - 36); // bottom gap so it doesn't hug the bottom
    setBounds(x, y, w, h);
}

void MainComponent::InstrumentPickerPanel::showForTrack(size_t trackIndex) {
    if (trackIndex >= owner.tracks.size()) return;
    currentTrackIndex = trackIndex;
    hoveredRow = -1;  // no stale hover highlight on reopen
    accentColor = owner.getAccentColor();
    list.getVerticalScrollBar().setColour(juce::ScrollBar::thumbColourId, accentColor.withAlpha(0.5f));

    buildRows();  // rescan so newly-added user instruments appear without an app restart

    applyWindowBounds();

    shown = true;
    setVisible(true);
    toFront(false);
    list.updateContent();
    list.getViewport()->setViewPosition(0, 0); // always open at the top ("Voice")
    repaint();

    // Detect clicks anywhere in the app so we can dismiss on click-off. Idempotent.
    juce::Desktop::getInstance().removeGlobalMouseListener(this);
    juce::Desktop::getInstance().addGlobalMouseListener(this);
}

void MainComponent::InstrumentPickerPanel::hide() {
    juce::Desktop::getInstance().removeGlobalMouseListener(this);
    shown = false;
    setVisible(false);
}

bool MainComponent::InstrumentPickerPanel::hitTest(int x, int y) {
    return getLocalBounds().contains(x, y);
}

void MainComponent::InstrumentPickerPanel::mouseDown(const juce::MouseEvent& e) {
    // Global-listener path: dismiss when the click lands outside the panel (and isn't a
    // right-click). Clicks on the list rows are descendants → the ListBox handles them.
    const bool clickInside = e.eventComponent == this ||
                             (e.eventComponent != nullptr && isParentOf(e.eventComponent));
    if (! clickInside) {
        if (e.mods.isRightButtonDown()) return;
        hide();
    }
}

void MainComponent::InstrumentPickerPanel::mouseMove(const juce::MouseEvent& e) {
    // Fires via the global mouse listener too, so resolve the row from the absolute
    // cursor position (eventComponent-independent). Outside the list → no hover.
    auto listPos = list.getLocalPoint(nullptr, e.getScreenPosition());
    int row = list.getLocalBounds().contains(listPos)
                  ? list.getRowContainingPosition(listPos.x, listPos.y) : -1;
    if (row >= 0 && row < static_cast<int>(rows.size()) && rows[static_cast<size_t>(row)].isHeader)
        row = -1;  // headers don't highlight
    if (row != hoveredRow) {
        int old = hoveredRow;
        hoveredRow = row;
        if (old >= 0) list.repaintRow(old);
        if (hoveredRow >= 0) list.repaintRow(hoveredRow);
    }
}

void MainComponent::InstrumentPickerPanel::paint(juce::Graphics& g) {
    auto b = getLocalBounds().toFloat();
    const float radius = 10.0f;  // matches SettingsPanel + EffectsPanel
    // Same recipe as EffectsPanel::paint: panel fill + inner shadow + thin dim border.
    g.setColour(DAWColors::panel);
    g.fillRoundedRectangle(b, radius);
    g.setColour(juce::Colour(0x10000000));
    g.fillRoundedRectangle(b.reduced(1.0f), radius - 1.0f);
    g.setColour(DAWColors::border.withAlpha(0.6f));
    g.drawRoundedRectangle(b.reduced(0.5f), radius, 1.0f);
}

void MainComponent::InstrumentPickerPanel::resized() {
    list.setBounds(getLocalBounds().reduced(8));
}

void MainComponent::InstrumentPickerPanel::paintListBoxItem(int rowNumber, juce::Graphics& g,
                                                            int width, int height, bool /*rowIsSelected*/) {
    if (rowNumber < 0 || rowNumber >= static_cast<int>(rows.size())) return;
    const auto& row = rows[static_cast<size_t>(rowNumber)];
    auto area = juce::Rectangle<int>(0, 0, width, height);

    if (row.isHeader) {
        // Faint divider above the heading (skip the very first row), then the accent label.
        if (rowNumber > 0) {
            g.setColour(juce::Colours::white.withAlpha(0.15f));
            g.drawLine(16.0f, 5.0f, static_cast<float>(width - 16), 5.0f, 1.0f);
        }
        g.setColour(accentColor);
        g.setFont(juce::FontOptions().withHeight(17.0f).withStyle("bold"));
        g.drawText(row.text, area.withTrimmedLeft(16).withTrimmedTop(6),
                   juce::Justification::centredLeft, true);
        return;
    }

    const bool isCurrent = (currentTrackIndex < owner.tracks.size()
                            && row.key == owner.tracks[currentTrackIndex].instrumentName);
    const bool isHovered = (rowNumber == hoveredRow);
    auto itemBounds = area.toFloat().reduced(6.0f, 2.0f);
    if (isCurrent) {
        g.setColour(accentColor.withAlpha(0.14f).overlaidWith(DAWColors::trackBg.brighter(0.08f)));
        g.fillRoundedRectangle(itemBounds, 6.0f);
        g.setColour(accentColor.withAlpha(0.55f));
        g.drawRoundedRectangle(itemBounds, 6.0f, 1.0f);
    } else if (isHovered) {
        // Same accent-tint hover the styled combo popup uses.
        g.setColour(accentColor.withAlpha(0.14f).overlaidWith(DAWColors::trackBg.brighter(0.08f)));
        g.fillRoundedRectangle(itemBounds, 6.0f);
    }

    g.setColour(isCurrent ? accentColor.brighter(0.15f) : DAWColors::text);
    g.setFont(juce::FontOptions().withHeight(13.0f).withStyle("bold"));
    g.drawText(row.text, area.reduced(28, 0), juce::Justification::centredLeft, true);

    if (isCurrent) {
        juce::Path check;
        const float x = static_cast<float>(area.getX() + 10);
        const float y = static_cast<float>(area.getCentreY());
        check.startNewSubPath(x, y);
        check.lineTo(x + 4.0f, y + 4.0f);
        check.lineTo(x + 10.0f, y - 4.0f);
        g.setColour(accentColor);
        g.strokePath(check, juce::PathStrokeType(1.8f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
    }
}

void MainComponent::InstrumentPickerPanel::listBoxItemClicked(int row, const juce::MouseEvent&) {
    if (row < 0 || row >= static_cast<int>(rows.size())) return;
    const auto& r = rows[static_cast<size_t>(row)];
    if (r.isHeader) return; // section headings aren't selectable
    owner.selectInstrumentForTrack(currentTrackIndex, r.key);
}

void MainComponent::selectInstrumentForTrack(size_t trackIndex, const std::string& key) {
    if (trackIndex < trackControlPanels.size() && trackControlPanels[trackIndex])
        trackControlPanels[trackIndex]->setInstrument(key); // reflect in the combo display
    onInstrumentChange(trackIndex, key);                    // existing apply pipeline (undo, processing)
    if (instrumentPicker) instrumentPicker->hide();
}
