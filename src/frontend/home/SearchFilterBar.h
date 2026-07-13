#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include <functional>
#include <memory>

class SearchFilterBar : public juce::Component,
                        public juce::TextEditor::Listener,
                        public juce::ComboBox::Listener {
public:
    enum class ViewMode { Grid, List };

    SearchFilterBar();
    ~SearchFilterBar() override;

    void paint(juce::Graphics& g) override;
    void resized() override;
    void mouseDown(const juce::MouseEvent& e) override;

    // TextEditor::Listener
    void textEditorTextChanged(juce::TextEditor& editor) override;

    // ComboBox::Listener
    void comboBoxChanged(juce::ComboBox* comboBox) override;

    // Get current state
    juce::String getSearchText() const;
    int getSortOption() const;  // 1=Recent, 2=Created, 3=Name, 4=Duration
    ViewMode getViewMode() const { return viewMode; }

    // Set sort option without triggering callback
    void setSortOptionSilent(int option);

    // Set accent color
    void setAccentColor(juce::Colour color);

    // Callbacks
    std::function<void(const juce::String&)> onSearchChanged;
    std::function<void(int)> onSortChanged;
    std::function<void(ViewMode)> onViewModeChanged;

    static constexpr int BAR_HEIGHT = 48;

private:
    // === VIEW MODE BUTTON ===
    class ViewModeButton : public juce::Component {
    public:
        ViewModeButton(bool isGridMode);
        void paint(juce::Graphics& g) override;
        void mouseDown(const juce::MouseEvent&) override;
        void mouseEnter(const juce::MouseEvent&) override { hovering = true; repaint(); }
        void mouseExit(const juce::MouseEvent&) override { hovering = false; repaint(); }

        void setActive(bool active) { isActive = active; repaint(); }
        void setAccentColor(juce::Colour color) { accentColor = color; repaint(); }
        std::function<void()> onClick;

    private:
        bool isGridMode;
        bool isActive = false;
        bool hovering = false;
        juce::Colour accentColor = juce::Colour(0xff4a9eff);
    };

    // Custom look and feel for search components
    class SearchBarLookAndFeel : public juce::LookAndFeel_V4 {
    public:
        SearchBarLookAndFeel() {
            // Transparent popup window background so the rounded panel's corners
            // don't show the LookAndFeel_V4 light default (the "white edges").
            // Matches DAWContextMenuLookAndFeel / ProjectContextMenuLookAndFeel.
            setColour(juce::PopupMenu::backgroundColourId, juce::Colour(0x00000000));
        }

        void drawTextEditorOutline(juce::Graphics& g, int width, int height,
                                   juce::TextEditor& editor) override;
        void fillTextEditorBackground(juce::Graphics& g, int width, int height,
                                      juce::TextEditor& editor) override;
        void drawComboBox(juce::Graphics& g, int width, int height, bool isButtonDown,
                         int buttonX, int buttonY, int buttonW, int buttonH,
                         juce::ComboBox& box) override;
        void drawPopupMenuItem(juce::Graphics& g, const juce::Rectangle<int>& area,
                              bool isSeparator, bool isActive, bool isHighlighted,
                              bool isTicked, bool hasSubMenu, const juce::String& text,
                              const juce::String& shortcut, const juce::Drawable* icon,
                              const juce::Colour* textColour) override;
        void drawPopupMenuBackground(juce::Graphics& g, int width, int height) override;
        void getIdealPopupMenuItemSize(const juce::String& text, bool isSeparator,
                                       int standardMenuItemHeight,
                                       int& idealWidth, int& idealHeight) override;

        void setAccentColor(juce::Colour color) { accentColor = color; }
        juce::Colour accentColor = juce::Colour(0xff4a9eff);
    };

    std::unique_ptr<SearchBarLookAndFeel> lookAndFeel;

    std::unique_ptr<juce::TextEditor> searchField;
    std::unique_ptr<juce::ComboBox> sortDropdown;
    std::unique_ptr<juce::Label> sortLabel;
    std::unique_ptr<ViewModeButton> gridButton;
    std::unique_ptr<ViewModeButton> listButton;

    ViewMode viewMode = ViewMode::Grid;
    juce::Colour accentColor = juce::Colour(0xff4a9eff);

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(SearchFilterBar)
};
