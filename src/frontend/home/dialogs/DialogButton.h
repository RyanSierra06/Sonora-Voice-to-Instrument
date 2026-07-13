#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include "home/DAWColors.h"

// Custom styled button for the dialog
class DialogButton : public juce::Component {
public:
    DialogButton(const juce::String& text, bool isPrimary)
        : label(text), primary(isPrimary) {}

    void paint(juce::Graphics& g) override {
        auto bounds = getLocalBounds().toFloat().reduced(1.0f);

        // Background
        juce::Colour bgColor;
        if (primary) {
            bgColor = hovering ? accentColor.brighter(0.1f) : accentColor;
        } else {
            bgColor = hovering ? DAWColors::buttonHover : DAWColors::button;
        }
        g.setColour(bgColor);
        g.fillRoundedRectangle(bounds, 6.0f);

        // Border
        g.setColour(primary ? accentColor.darker(0.2f) : DAWColors::buttonBorder);
        g.drawRoundedRectangle(bounds, 6.0f, 1.0f);

        // Text
        g.setColour(primary ? juce::Colours::white : DAWColors::text);
        g.setFont(juce::FontOptions().withHeight(13.0f).withStyle("bold"));
        g.drawText(label, bounds, juce::Justification::centred);
    }

    void mouseEnter(const juce::MouseEvent&) override { hovering = true; repaint(); }
    void mouseExit(const juce::MouseEvent&) override { hovering = false; repaint(); }
    void mouseDown(const juce::MouseEvent&) override {
        if (onClick) onClick();
    }

    void setAccentColor(juce::Colour color) { accentColor = color; repaint(); }

    std::function<void()> onClick;

private:
    juce::String label;
    bool primary;
    bool hovering = false;
    juce::Colour accentColor = juce::Colour(0xff4a9eff);
};
