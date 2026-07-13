#pragma once

// Defines MainComponent::FXClipBrowserPanel, extracted verbatim from MainComponent.h.
// Included ONLY from the bottom of editor/core/MainComponent.h, after the
// enclosing class is complete. Do not include directly.

// Non-modal browser of bundled FX clips (risers/impacts/sweeps). Mirrors
// InstrumentPickerPanel: floats over the track area, dismisses on click-off.
// Single click on a clip previews it; "Add to Track" / double-click inserts it.
class MainComponent::FXClipBrowserPanel : public juce::Component, public juce::ListBoxModel {
public:
    FXClipBrowserPanel(MainComponent& parent);
    ~FXClipBrowserPanel() override;
    void paint(juce::Graphics& g) override;
    void resized() override;
    void mouseDown(const juce::MouseEvent& e) override;
    void mouseMove(const juce::MouseEvent& e) override;
    bool hitTest(int x, int y) override;
    void show();
    void hide();
    bool isVisible() const { return shown; }
    void setAccentColor(juce::Colour c) { accentColor = c; list.repaint(); repaint(); }
    void applyWindowBounds();

    // ListBoxModel
    int getNumRows() override { return static_cast<int>(rows.size()); }
    void paintListBoxItem(int rowNumber, juce::Graphics& g, int width, int height, bool rowIsSelected) override;
    void listBoxItemClicked(int row, const juce::MouseEvent& e) override;

private:
    struct Row { bool isHeader; juce::String text; std::string key; juce::String file; };
    void buildRows();                                // scan resources/fxclips/<category>/
    bool rowEntry(int row, FXClipEntry& out) const;  // false for headers / out-of-range
    MainComponent& owner;
    juce::ListBox list;
    std::vector<Row> rows;
    int selectedRow = -1;  // last previewed row (drives highlight + preview)
    int hoveredRow = -1;   // row under cursor (highlights the row + lights up its + button)
    bool shown = false;
    juce::Colour accentColor { 0xff4a9eff };
};
