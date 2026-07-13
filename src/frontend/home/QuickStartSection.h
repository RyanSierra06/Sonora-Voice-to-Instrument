#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include <functional>
#include <memory>

class QuickStartSection : public juce::Component {
public:
    QuickStartSection();
    ~QuickStartSection() override = default;

    void paint(juce::Graphics& g) override;
    void resized() override;

    // Set accent color for the section
    void setAccentColor(juce::Colour color);

    // Callbacks
    std::function<void()> onNewProject;
    std::function<void()> onImportAudio;
    std::function<void()> onOpenHelp;

    static constexpr int SECTION_HEIGHT = 94;

private:
    juce::Colour accentColor = juce::Colour(0xff4a9eff);  // Default blue

    // === ACTION CARD ===
    class ActionCard : public juce::Component {
    public:
        enum class Style { Primary, Secondary };

        ActionCard(const juce::String& title, const juce::String& subtitle,
                   const juce::String& icon, Style style = Style::Secondary);

        void paint(juce::Graphics& g) override;
        void mouseEnter(const juce::MouseEvent&) override;
        void mouseExit(const juce::MouseEvent&) override;
        void mouseDown(const juce::MouseEvent&) override;
        void mouseUp(const juce::MouseEvent&) override;

        void setAccentColor(juce::Colour color);
        std::function<void()> onClick;

        static constexpr int CARD_WIDTH = 160;
        static constexpr int CARD_HEIGHT = 70;

    private:
        juce::String title;
        juce::String subtitle;
        juce::String icon;
        Style style;
        bool hovering = false;
        bool pressing = false;
        juce::Colour accentColor = juce::Colour(0xff4a9eff);

        void drawIcon(juce::Graphics& g, juce::Rectangle<float> bounds);
    };

    std::unique_ptr<ActionCard> newProjectCard;
    std::unique_ptr<ActionCard> importAudioCard;
    std::unique_ptr<ActionCard> helpCard;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(QuickStartSection)
};
