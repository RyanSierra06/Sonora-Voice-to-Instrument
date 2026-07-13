#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include "home/DAWColors.h"

// ============================================================================
// Custom LookAndFeel for HomeScreen
// ============================================================================

class HomeScreenLookAndFeel : public juce::LookAndFeel_V4 {
public:
    void drawButtonBackground(juce::Graphics& g, juce::Button& button,
                             const juce::Colour& backgroundColour,
                             bool shouldDrawButtonAsHighlighted,
                             bool shouldDrawButtonAsDown) override {
        auto bounds = button.getLocalBounds().toFloat().reduced(0.5f, 0.5f);

        juce::Colour baseColour = backgroundColour;
        bool hasCustomColor = (backgroundColour != DAWColors::button);

        if (hasCustomColor) {
            if (shouldDrawButtonAsDown) {
                baseColour = backgroundColour.darker(0.15f);
            } else if (shouldDrawButtonAsHighlighted) {
                baseColour = backgroundColour.brighter(0.1f);
            }
        } else {
            if (shouldDrawButtonAsDown) {
                baseColour = DAWColors::buttonActive;
            } else if (shouldDrawButtonAsHighlighted) {
                baseColour = DAWColors::buttonHover;
            }
        }

        g.setColour(baseColour);
        g.fillRoundedRectangle(bounds, 4.0f);

        g.setColour(DAWColors::buttonBorder);
        g.drawRoundedRectangle(bounds, 4.0f, 1.0f);
    }

    void drawButtonText(juce::Graphics& g, juce::TextButton& button,
                       bool, bool) override {
        g.setColour(button.findColour(juce::TextButton::textColourOffId));
        g.setFont(juce::FontOptions().withHeight(13.0f).withStyle("bold"));
        g.drawText(button.getButtonText(), button.getLocalBounds(),
                   juce::Justification::centred, true);
    }

    void drawPopupMenuItem(juce::Graphics& g, const juce::Rectangle<int>& area,
                          bool isSeparator, bool isActive, bool isHighlighted,
                          bool, bool,
                          const juce::String& text, const juce::String&,
                          const juce::Drawable*, const juce::Colour*) override {
        if (isSeparator) {
            auto separatorArea = area.reduced(16, 0).withHeight(1);
            g.setColour(DAWColors::border.withAlpha(0.4f));
            g.fillRect(separatorArea);
            return;
        }

        // Rounded highlight background for better visual appeal
        if (isHighlighted) {
            auto highlightBounds = area.reduced(6, 2).toFloat();
            g.setColour(DAWColors::accentSubtle);
            g.fillRoundedRectangle(highlightBounds, 4.0f);
        }

        // Better text styling
        g.setColour(isActive ? DAWColors::text : DAWColors::textDim);
        g.setFont(juce::FontOptions().withHeight(13.0f));
        g.drawText(text, area.reduced(16, 0), juce::Justification::centredLeft);
    }

    void drawPopupMenuBackground(juce::Graphics& g, int width, int height) override {
        // Subtle drop shadow
        g.setColour(juce::Colours::black.withAlpha(0.3f));
        g.fillRoundedRectangle(2.0f, 3.0f, static_cast<float>(width - 2),
                               static_cast<float>(height - 2), 6.0f);

        // Main background with gradient for depth
        juce::ColourGradient bgGradient(
            DAWColors::surface.brighter(0.02f), 0.0f, 0.0f,
            DAWColors::surface.darker(0.02f), 0.0f, static_cast<float>(height),
            false
        );
        g.setGradientFill(bgGradient);
        g.fillRoundedRectangle(0.0f, 0.0f, static_cast<float>(width),
                               static_cast<float>(height), 6.0f);

        // Subtle border
        g.setColour(DAWColors::buttonBorder.withAlpha(0.5f));
        g.drawRoundedRectangle(0.5f, 0.5f, width - 1.0f, height - 1.0f, 6.0f, 1.0f);
    }
};

// ============================================================================
// ProjectContextMenuLookAndFeel
// ----------------------------------------------------------------------------
// Mirrors DAWContextMenuLookAndFeel from MainComponent.cpp so the home-page
// project right-click popup looks identical to the audio-clip right-click popup:
// 10px rounded panel, soft drop shadow + inner shadow, thin border, neutral row
// hover, bold rows, tick dots. The editor's grays are hardcoded here (rather
// than using the home screen's DAWColors palette, which is slightly darker) so
// the two popups match exactly. Uses the WithOptions overrides, which are the
// ones JUCE actually invokes.
// ============================================================================
class ProjectContextMenuLookAndFeel : public juce::LookAndFeel_V4 {
public:
    ProjectContextMenuLookAndFeel() {
        setColour(juce::PopupMenu::backgroundColourId, juce::Colour(0x00000000));
    }

    void drawPopupMenuBackgroundWithOptions(juce::Graphics& g, int w, int h,
                                            const juce::PopupMenu::Options&) override {
        auto bounds = juce::Rectangle<float>(0.5f, 0.5f, w - 1.0f, h - 1.0f);
        constexpr float radius = 10.0f; // matches SettingsPanel + EffectsPanel
        // Soft drop shadow under the panel
        g.setColour(juce::Colours::black.withAlpha(0.30f));
        g.fillRoundedRectangle(bounds.translated(0.0f, 2.0f), radius);
        // Panel fill + inner shadow + thin border (clip-menu grays)
        g.setColour(juce::Colour(0xff2d2d2d));
        g.fillRoundedRectangle(bounds, radius);
        g.setColour(juce::Colour(0x10000000));
        g.fillRoundedRectangle(bounds.reduced(1.0f), radius - 1.0f);
        g.setColour(juce::Colour(0xff353535).withAlpha(0.6f));
        g.drawRoundedRectangle(bounds, radius, 1.0f);
    }

    void drawPopupMenuItemWithOptions(juce::Graphics& g, const juce::Rectangle<int>& area,
                                      bool isHighlighted, const juce::PopupMenu::Item& item,
                                      const juce::PopupMenu::Options&) override {
        auto bounds = area.toFloat().reduced(8.0f, 3.0f); // more breathing room

        if (item.isSeparator) {
            float y = bounds.getCentreY();
            g.setColour(juce::Colour(0xff353535).withAlpha(0.5f));
            g.drawLine(bounds.getX() + 4.0f, y, bounds.getRight() - 4.0f, y, 1.0f);
            return;
        }

        // Neutral row hover — Settings-panel feel (no accent tint).
        if (isHighlighted && item.isEnabled) {
            g.setColour(juce::Colour(0xff202020).brighter(0.20f));
            g.fillRoundedRectangle(bounds, 6.0f);
        }

        const auto textColor = item.isEnabled ? juce::Colour(0xffe8e8e8)
                                              : juce::Colour(0xff888888);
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
