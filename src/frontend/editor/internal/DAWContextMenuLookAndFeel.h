#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include "editor/internal/EditorColors.h"

// Right-click clip context menu — visually mirrors the Settings / Effects
// slide-out panels (10px radius, dim border, neutral row hover) rather than
// the combo dropdown style used for instrument selectors.
class DAWContextMenuLookAndFeel : public juce::LookAndFeel_V4 {
public:
    DAWContextMenuLookAndFeel() {
        setColour(juce::PopupMenu::backgroundColourId, juce::Colour(0x00000000));
    }

    void drawPopupMenuBackgroundWithOptions(juce::Graphics& g, int w, int h,
                                            const juce::PopupMenu::Options&) override {
        auto bounds = juce::Rectangle<float>(0.5f, 0.5f, w - 1.0f, h - 1.0f);
        constexpr float radius = 10.0f; // matches SettingsPanel + EffectsPanel
        // Soft drop shadow under the panel
        g.setColour(juce::Colours::black.withAlpha(0.30f));
        g.fillRoundedRectangle(bounds.translated(0.0f, 2.0f), radius);
        // Panel fill + inner shadow + thin border, same recipe as EffectsPanel::paint
        g.setColour(DAWColors::button);
        g.fillRoundedRectangle(bounds, radius);
        g.setColour(juce::Colour(0x10000000));
        g.fillRoundedRectangle(bounds.reduced(1.0f), radius - 1.0f);
        g.setColour(DAWColors::border.withAlpha(0.6f));
        g.drawRoundedRectangle(bounds, radius, 1.0f);
    }

    void drawPopupMenuItemWithOptions(juce::Graphics& g, const juce::Rectangle<int>& area,
                                      bool isHighlighted, const juce::PopupMenu::Item& item,
                                      const juce::PopupMenu::Options&) override {
        auto bounds = area.toFloat().reduced(8.0f, 3.0f); // more breathing room

        if (item.isSeparator) {
            float y = bounds.getCentreY();
            g.setColour(DAWColors::border.withAlpha(0.5f));
            g.drawLine(bounds.getX() + 4.0f, y, bounds.getRight() - 4.0f, y, 1.0f);
            return;
        }

        // Neutral row hover — Settings-panel feel (no accent tint).
        if (isHighlighted && item.isEnabled) {
            g.setColour(DAWColors::trackBg.brighter(0.20f));
            g.fillRoundedRectangle(bounds, 6.0f);
        }

        const auto textColor = item.isEnabled ? DAWColors::text : DAWColors::textDim;
        g.setColour(textColor);
        g.setFont(juce::FontOptions().withHeight(13.0f).withStyle("bold"));
        auto textBounds = bounds.reduced(10.0f, 0.0f);
        g.drawText(item.text, textBounds.toNearestInt(),
                   juce::Justification::centredLeft, true);

        if (item.isTicked) {
            float dot = 6.0f;
            auto d = juce::Rectangle<float>(textBounds.getRight() - dot - 4.0f,
                                            textBounds.getCentreY() - dot * 0.5f,
                                            dot, dot);
            g.setColour(textColor);
            g.fillEllipse(d);
        }
    }

    void getIdealPopupMenuItemSizeWithOptions(const juce::String& text, bool isSeparator,
                                              int standardMenuItemHeight,
                                              int& idealWidth, int& idealHeight,
                                              const juce::PopupMenu::Options&) override {
        if (isSeparator) {
            idealHeight = 10;
            idealWidth = 100;
            return;
        }
        juce::Font font(juce::FontOptions().withHeight(13.0f).withStyle("bold"));
        idealHeight = juce::jmax(32, standardMenuItemHeight + 8); // taller rows
        juce::GlyphArrangement glyphs;
        glyphs.addLineOfText(font, text, 0.0f, 0.0f);
        idealWidth = static_cast<int>(std::ceil(glyphs.getBoundingBox(0, -1, false).getWidth())) + 36;
    }
};
