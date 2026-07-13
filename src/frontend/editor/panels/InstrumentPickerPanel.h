#pragma once

// Defines MainComponent::InstrumentPickerPanel, extracted verbatim from MainComponent.h.
// Included ONLY from the bottom of editor/core/MainComponent.h, after the
// enclosing class is complete. Do not include directly.

// Non-modal floating instrument picker — replaces the modal ComboBox popup so it
// stays open while the user scrolls the track area and closes only on click-off
// (same global-mouse-listener dismissal as EffectsPanel). A juce::ListBox supplies
// the internal scrolling; rows come from instrumentCatalog().
class MainComponent::InstrumentPickerPanel : public juce::Component, public juce::ListBoxModel {
public:
    InstrumentPickerPanel(MainComponent& parent);
    ~InstrumentPickerPanel() override;
    void paint(juce::Graphics& g) override;
    void resized() override;
    void mouseDown(const juce::MouseEvent& e) override;
    void mouseMove(const juce::MouseEvent& e) override;
    bool hitTest(int x, int y) override;
    void showForTrack(size_t trackIndex);
    void hide();
    bool isVisible() const { return shown; }
    void setAccentColor(juce::Colour c) { accentColor = c; list.repaint(); repaint(); }
    void applyWindowBounds();  // pin to the fixed region (shared by showForTrack + resized)

    // ListBoxModel
    int getNumRows() override { return static_cast<int>(rows.size()); }
    void paintListBoxItem(int rowNumber, juce::Graphics& g, int width, int height, bool rowIsSelected) override;
    void listBoxItemClicked(int row, const juce::MouseEvent& e) override;

private:
    struct Row { bool isHeader; juce::String text; std::string key; };
    // Flatten instrumentCatalog() + customInstrumentSection() into rows. Called
    // from the ctor and on every showForTrack() so freshly-dropped user
    // instruments appear without an app restart (same pattern as the FX browser).
    void buildRows();
    MainComponent& owner;
    juce::ListBox list;
    std::vector<Row> rows;
    size_t currentTrackIndex = 0;
    bool shown = false;
    int hoveredRow = -1;  // list row under the cursor (-1 = none); drives hover highlight
    juce::Colour accentColor { 0xff4a9eff };
};
