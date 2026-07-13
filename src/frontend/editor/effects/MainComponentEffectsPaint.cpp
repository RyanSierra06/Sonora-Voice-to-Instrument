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

void MainComponent::EffectsPanel::paint(juce::Graphics& g) {
    auto bounds = getLocalBounds().toFloat();

    // Draw panel background with rounded corners
    g.setColour(DAWColors::panel);
    g.fillRoundedRectangle(bounds, 10.0f);

    // Subtle inner shadow effect
    g.setColour(juce::Colour(0x10000000));
    g.fillRoundedRectangle(bounds.reduced(1, 1), 9.0f);

    // Draw border with accent color hint
    g.setColour(DAWColors::border.withAlpha(0.6f));
    g.drawRoundedRectangle(bounds.reduced(0.5f, 0.5f), 10.0f, 1.0f);

    // Header icon size and Y position (same for both X and redo)
    float iconSize = 22.0f;
    float iconY = bounds.getY() + 12;

    // Draw close button (X) in top-left with border box
    float closeButtonX = bounds.getX() + 10;
    closeButtonBounds = juce::Rectangle<float>(closeButtonX, iconY, iconSize, iconSize);

    // Always draw border box around close button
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

    // Draw title centered (aligned with the header icon row)
    g.setColour(DAWColors::text);
    g.setFont(juce::FontOptions().withHeight(15.0f).withStyle("bold"));
    g.drawText("Effects", bounds.getX(), bounds.getY() + 11,
               bounds.getWidth(), 20, juce::Justification::centred);

    // Draw copy button with border box (next to close button)
    {
        copyButtonBounds = juce::Rectangle<float>(bounds.getX() + 40, iconY, iconSize, iconSize);
        g.setColour(DAWColors::border.withAlpha(0.5f));
        g.drawRoundedRectangle(copyButtonBounds, 4.0f, 1.0f);
        if (copyButtonHovered) {
            g.setColour(DAWColors::buttonHover);
            g.fillRoundedRectangle(copyButtonBounds, 4.0f);
        }
        drawCopyGlyph(g, copyButtonBounds,
                      copyButtonHovered ? DAWColors::text : DAWColors::textDim);
    }

    // Draw paste button with border box (next to copy button)
    {
        pasteButtonBounds = juce::Rectangle<float>(bounds.getX() + 70, iconY, iconSize, iconSize);
        g.setColour(DAWColors::border.withAlpha(0.5f));
        g.drawRoundedRectangle(pasteButtonBounds, 4.0f, 1.0f);
        if (pasteButtonHovered) {
            g.setColour(DAWColors::buttonHover);
            g.fillRoundedRectangle(pasteButtonBounds, 4.0f);
        }
        bool hasEffects = !owner.effectsClipboard.empty();
        juce::Colour pasteColor = pasteButtonHovered && hasEffects ? DAWColors::text
                                  : hasEffects ? DAWColors::textDim
                                  : DAWColors::textDim.withAlpha(0.3f);
        drawPasteGlyph(g, pasteButtonBounds, pasteColor);
    }

    // Draw reset (redo) icon in top-right with border box (matching close button)
    {
        auto redoBounds = juce::Rectangle<float>(bounds.getRight() - 10 - iconSize, iconY, iconSize, iconSize);
        g.setColour(DAWColors::border.withAlpha(0.5f));
        g.drawRoundedRectangle(redoBounds, 4.0f, 1.0f);
        drawResetGlyph(g, redoBounds, DAWColors::textDim);
    }

    // Draw clip name subtitle centered, clearly below the title/icon row
    if (clipName.isNotEmpty()) {
        g.setColour(DAWColors::textDim);
        g.setFont(juce::FontOptions().withHeight(11.0f));
        g.drawText(clipName, bounds.getX(), bounds.getY() + 34,
                   bounds.getWidth(), 14, juce::Justification::centred);
    }

    // Draw subtle separator line below header
    g.setColour(DAWColors::border.withAlpha(0.4f));
    g.drawLine(bounds.getX() + 12, bounds.getY() + 52, bounds.getX() + bounds.getWidth() - 12, bounds.getY() + 52, 1.0f);
}

void MainComponent::EffectsPanel::resized() {
    auto area = getLocalBounds();

    // Position reset button in header area (top-right, matching paint positions)
    resetButton.setBounds(area.getRight() - 32, area.getY() + 12, 22, 22);

    // Viewport fills everything below header
    auto viewportArea = area;
    viewportArea.removeFromTop(HEADER_HEIGHT);
    viewportArea.reduce(2, 2);
    viewport.setBounds(viewportArea);

    // Layout content inside the content component. resized() is the single source
    // of truth for divider positions: it records them in dividerYs so
    // ContentComponent::paint draws lines that always sit between sections.
    int contentWidth = viewportArea.getWidth();
    int yPos = 8;
    dividerYs.clear();
    const int gap = 12;  // inter-section gap; the divider sits centered in it

    // --- Clip Volume section ---
    if (clipVolumeSlider) {
        if (clipVolumeLabel)
            clipVolumeLabel->setBounds(10, yPos, contentWidth - 80, 18);
        if (clipVolumeValueLabel)
            clipVolumeValueLabel->setBounds(contentWidth - 64, yPos, 54, 18);
        clipVolumeSlider->setBounds(10, yPos + 22, contentWidth - 20, 18);
        yPos += 22 + 18;                       // label row + slider
        if (normalizeButton) {
            normalizeButton->setBounds(10, yPos + 6, contentWidth - 20, 24);
            yPos += 6 + 24;                    // Normalize button row
        }
        dividerYs.push_back(yPos + gap / 2);
        yPos += gap;
    }

    // --- Key Change section (header with reset icon, then Key/Scale dropdowns) ---
    if (keyComboClip && scaleComboClip) {
        if (clipKeyLabel)
            clipKeyLabel->setBounds(10, yPos, contentWidth - 40, 20);
        if (clipKeyResetButton)
            clipKeyResetButton->setBounds(contentWidth - 28, yPos + 1, 18, 18);
        const int cy = yPos + 26;
        const int halfW = (contentWidth - 30) / 2;
        keyComboClip->setBounds(10, cy, halfW, 24);
        scaleComboClip->setBounds(10 + halfW + 10, cy, halfW, 24);
        yPos = cy + 24;
        dividerYs.push_back(yPos + gap / 2);
        yPos += gap;

        // --- Suggested section (its own divided block) ---
        if (suggestLabel && suggestLabel->isVisible()) {
            suggestApplyButton->setBounds(contentWidth - 64, yPos, 54, 24);
            suggestLabel->setBounds(10, yPos + 2, contentWidth - 80, 20);
            yPos += 24;
            dividerYs.push_back(yPos + gap / 2);
            yPos += gap;
        }
    }

    // --- Effect sections ---
    for (size_t si = 0; si < sections.size(); ++si) {
        auto& section = sections[si];

        // Section header row: [Expand] [Name] ... [Reset]
        const int headerY = yPos;
        if (section->expandButton)
            section->expandButton->setBounds(6, headerY + 3, 16, 16);
        if (section->resetButton)
            section->resetButton->setBounds(contentWidth - 28, headerY + 3, 18, 18);
        if (section->nameLabel)
            section->nameLabel->setBounds(26, headerY, contentWidth - 58, 22);
        yPos += 28;

        if (section->expanded) {
            if (section->generalSlider)
                section->generalSlider->setVisible(false);
            for (auto& slider : section->sliders) {
                slider->setVisible(true);
                slider->setBounds(10, yPos, contentWidth - 20, 26);
                yPos += 30;
            }
        } else {
            for (auto& slider : section->sliders)
                slider->setVisible(false);
            if (section->generalSlider) {
                section->generalSlider->setVisible(true);
                section->generalSlider->setBounds(10, yPos, contentWidth - 20, 26);
                yPos += 30;
            }
        }

        if (si + 1 < sections.size())
            dividerYs.push_back(yPos + 4);  // divider between effect sections
        yPos += 8;
    }

    contentComponent->setSize(contentWidth, yPos);
}

void MainComponent::EffectsPanel::ContentComponent::paint(juce::Graphics& g) {
    // Divider lines between sections. resized() records their Y positions in
    // panel.dividerYs (single source of truth), so the lines always sit in the
    // inter-section gaps — never on top of a label.
    g.setColour(DAWColors::border.withAlpha(0.3f));
    const float x1 = 12.0f, x2 = static_cast<float>(getWidth() - 12);
    for (int y : panel.dividerYs)
        g.drawLine(x1, static_cast<float>(y), x2, static_cast<float>(y), 1.0f);
}

int MainComponent::EffectsPanel::calculateContentHeight() const {
    const int gap = 12;
    int height = 8; // top padding
    if (clipVolumeSlider) {
        height += (22 + 18) + (6 + 24) + gap; // Clip Volume + Normalize button + divider gap
    }
    if (keyComboClip && scaleComboClip) {
        height += (26 + 24) + gap;            // Key Change header + dropdowns + gap
        if (suggestLabel && suggestLabel->isVisible())
            height += 24 + gap;               // Suggested section + gap
    }
    for (auto& section : sections) {
        height += 28; // section header
        if (section->expanded) {
            height += static_cast<int>(section->sliders.size()) * 30; // detailed slider rows
        } else {
            height += 30; // general slider row
        }
        height += 8; // spacing between sections
    }
    return height;
}

// Two overlapping rounded rectangles forming a "copy" pages glyph.
void MainComponent::EffectsPanel::drawCopyGlyph(juce::Graphics& g, juce::Rectangle<float> bounds, juce::Colour color) {
    auto box = bounds.reduced(5.0f);
    float w = box.getWidth() * 0.65f;
    float h = box.getHeight() * 0.65f;

    // Back page (top-right)
    juce::Rectangle<float> back(box.getX() + box.getWidth() - w,
                                box.getY(), w, h);
    // Front page (bottom-left)
    juce::Rectangle<float> front(box.getX(),
                                 box.getY() + box.getHeight() - h, w, h);

    g.setColour(color);
    g.drawRoundedRectangle(back, 1.5f, 1.0f);
    // Erase the overlap on the back outline by filling the front page bg first,
    // then drawing its outline on top
    g.setColour(juce::Colours::transparentBlack);
    g.setColour(color);
    g.drawRoundedRectangle(front, 1.5f, 1.0f);
}

// Clipboard outline + small tab at the top.
void MainComponent::EffectsPanel::drawPasteGlyph(juce::Graphics& g, juce::Rectangle<float> bounds, juce::Colour color) {
    auto box = bounds.reduced(4.5f);
    float bodyTop = box.getY() + box.getHeight() * 0.18f;
    juce::Rectangle<float> body(box.getX(), bodyTop,
                                box.getWidth(), box.getHeight() - (bodyTop - box.getY()));

    g.setColour(color);
    g.drawRoundedRectangle(body, 1.5f, 1.0f);

    // Tab at top (the clip on a clipboard)
    float tabW = box.getWidth() * 0.5f;
    float tabH = box.getHeight() * 0.28f;
    juce::Rectangle<float> tab(box.getCentreX() - tabW * 0.5f,
                               box.getY(), tabW, tabH);
    g.drawRoundedRectangle(tab, 1.0f, 1.0f);
}

// Curved arrow ("reset") — circular arc with an arrowhead at one end.
void MainComponent::EffectsPanel::drawResetGlyph(juce::Graphics& g, juce::Rectangle<float> bounds, juce::Colour color) {
    auto box = bounds.reduced(4.5f);
    float cx = box.getCentreX();
    float cy = box.getCentreY();
    float r = std::min(box.getWidth(), box.getHeight()) * 0.5f;

    juce::Path arc;
    // Start a bit past 12 o'clock, sweep most of the way around (skip a wedge
    // near the right side so the arrowhead can sit there).
    arc.addCentredArc(cx, cy, r, r, 0.0f,
                      -juce::MathConstants<float>::halfPi * 0.4f,
                      juce::MathConstants<float>::pi * 1.55f,
                      true);
    g.setColour(color);
    g.strokePath(arc, juce::PathStrokeType(1.2f));

    // Arrowhead at the top, pointing slightly clockwise to suggest "redo".
    float ax = cx + r * std::sin(-juce::MathConstants<float>::halfPi * 0.4f);
    float ay = cy - r * std::cos(-juce::MathConstants<float>::halfPi * 0.4f);
    juce::Path head;
    head.addTriangle(ax - 3.0f, ay - 1.0f,
                     ax + 1.5f, ay - 4.0f,
                     ax + 1.5f, ay + 3.0f);
    g.fillPath(head);
}
