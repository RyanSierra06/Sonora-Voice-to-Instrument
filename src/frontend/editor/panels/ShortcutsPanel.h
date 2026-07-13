#pragma once

// Defines MainComponent::ShortcutsPanel, extracted verbatim from MainComponent.h.
// Included ONLY from the bottom of editor/core/MainComponent.h, after the
// enclosing class is complete. Do not include directly.

// Keyboard shortcuts panel
class MainComponent::ShortcutsPanel : public juce::Component, public juce::Timer {
public:
    ShortcutsPanel(MainComponent& parent);
    void paint(juce::Graphics& g) override;
    void resized() override;
    void timerCallback() override;
    void mouseDown(const juce::MouseEvent& e) override;
    void mouseWheelMove(const juce::MouseEvent& e, const juce::MouseWheelDetails& wheel) override;
    bool hitTest(int x, int y) override; // Only intercept clicks within visible panel
    void show();
    void hide();
    bool isVisible() const { return visible; }

    static constexpr int PANEL_WIDTH = 400;
    static constexpr int PANEL_HEIGHT = 500;

private:
    MainComponent& owner;
    bool visible = false;
    float animationProgress = 0.0f; // 0.0 = hidden, 1.0 = shown
    static constexpr float ANIMATION_SPEED = 0.15f;
    float scrollOffset = 0.0f; // For scrolling shortcuts list
    float maxScrollOffset = 0.0f; // Calculated based on content height
};
