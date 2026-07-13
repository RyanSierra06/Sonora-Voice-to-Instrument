#pragma once

// Defines MainComponent::BpmControl, extracted verbatim from MainComponent.h.
// Included ONLY from the bottom of editor/core/MainComponent.h, after the
// enclosing class is complete. Do not include directly.

// BPM control with custom inline text input and up/down arrows
class MainComponent::BpmControl : public juce::Component, public juce::SettableTooltipClient, private juce::Timer {
public:
    BpmControl();
    ~BpmControl() override;
    void paint(juce::Graphics& g) override;
    void resized() override;
    void mouseEnter(const juce::MouseEvent& e) override;
    void mouseExit(const juce::MouseEvent& e) override;
    void mouseDown(const juce::MouseEvent& e) override;
    void mouseWheelMove(const juce::MouseEvent& e, const juce::MouseWheelDetails& wheel) override;
    bool keyPressed(const juce::KeyPress& key) override;
    void focusLost(FocusChangeType cause) override;
    void timerCallback() override;

    void setBpm(float newBpm);
    float getBpm() const { return bpm; }
    void setAccentColor(juce::Colour color) { accentColor = color; repaint(); }
    void setInCapsule(bool v) { inCapsule = v; repaint(); }

    std::function<void(float)> onBpmChange;

private:
    void incrementBpm();
    void decrementBpm();
    void commitTextEdit();
    void startEditing();
    void stopEditing();

    float bpm = 120.0f;
    bool isHovered = false;
    bool isEditing = false;
    bool cursorVisible = true;
    bool inCapsule = false;
    juce::String editText;
    juce::Colour accentColor;
};
