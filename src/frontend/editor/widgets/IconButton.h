#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

// Icon button class for custom icons (used by multiple components)
class IconButton : public juce::Button {
public:
    enum IconType {
        HamburgerMenu,
        SettingsGear,
        MetronomeDot,
        Home,
        Mute,
        Solo,
        Delete,
        Scissors
    };

    IconButton(const juce::String& name, IconType type);
    void paintButton(juce::Graphics& g, bool shouldDrawButtonAsHighlighted, bool shouldDrawButtonAsDown) override;
    void setActive(bool active) { isActive = active; repaint(); }
    bool getActive() const { return isActive; }
    void setAccentColor(juce::Colour color) { accentColor = color; repaint(); }

    // When inside a pill capsule, the button draws only its icon and lets the
    // capsule painted behind it provide the fill/border.
    void setInCapsule(bool v) { inCapsule = v; repaint(); }

    // Font Awesome font (public for reuse by other components)
    static juce::Font getFontAwesomeFont();

private:
    IconType iconType;
    bool isActive = false;
    bool inCapsule = false;
    juce::Colour accentColor = juce::Colour(0xff4a9eff); // Default accent color

    static juce::String getIconCharacter(IconType type);

    // Draw methods for icons that don't use Font Awesome
    void drawHamburgerMenu(juce::Graphics& g, juce::Rectangle<float> bounds);
    void drawSettingsGear(juce::Graphics& g, juce::Rectangle<float> bounds);
    void drawMetronomeDot(juce::Graphics& g, juce::Rectangle<float> bounds);
    void drawHomeIcon(juce::Graphics& g, juce::Rectangle<float> bounds);
    void drawMuteIcon(juce::Graphics& g, juce::Rectangle<float> bounds);
    void drawSoloIcon(juce::Graphics& g, juce::Rectangle<float> bounds);
    void drawTrashIcon(juce::Graphics& g, juce::Rectangle<float> bounds);
    void drawScissorsIcon(juce::Graphics& g, juce::Rectangle<float> bounds);
};
