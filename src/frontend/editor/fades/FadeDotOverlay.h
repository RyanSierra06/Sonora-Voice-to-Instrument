#pragma once

// Defines MainComponent::FadeDotOverlay, extracted verbatim from MainComponent.h.
// Included ONLY from the bottom of editor/core/MainComponent.h, after the
// enclosing class is complete. Do not include directly.

// Full-window pass-through layer that draws the fade handle DOTS on top of EVERYTHING (including
// the track-controls column and the dim), so a dot on a clip jammed against the controls sticks
// out OVER them instead of being clipped by the lane viewport. Purely visual — never intercepts
// clicks (the dots are still grabbed via the waveform's hit-test). Active only while fade-editing.
class MainComponent::FadeDotOverlay : public juce::Component {
public:
    FadeDotOverlay(MainComponent& parent) : owner(parent) {
        // Intercept mouse, but let hitTest decide per-point: this layer only catches a press that
        // lands within a fade dot's grab radius (even over the track-controls menu, so the leftward
        // grab grace isn't cut off), and stays pass-through everywhere else.
        setInterceptsMouseClicks(true, false);
    }
    void paint(juce::Graphics& g) override;
    bool hitTest(int x, int y) override;   // true ONLY within a visible fade dot's grab radius
    void mouseDown(const juce::MouseEvent& e) override;
    void mouseDrag(const juce::MouseEvent& e) override;
    void mouseUp(const juce::MouseEvent& e) override;
    void mouseMove(const juce::MouseEvent& e) override;
private:
    MainComponent& owner;
};
