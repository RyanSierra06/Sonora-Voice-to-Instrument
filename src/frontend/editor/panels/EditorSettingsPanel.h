#pragma once

// Defines MainComponent::SettingsPanel, extracted verbatim from MainComponent.h.
// Included ONLY from the bottom of editor/core/MainComponent.h, after the
// enclosing class is complete. Do not include directly.

// Settings panel
class MainComponent::SettingsPanel : public juce::Component, public juce::Timer, public juce::Button::Listener, public juce::ComboBox::Listener, public juce::Slider::Listener {
public:
    SettingsPanel(MainComponent& parent);
    ~SettingsPanel() override;
    void paint(juce::Graphics& g) override;
    void resized() override;
    void timerCallback() override;
    void mouseDown(const juce::MouseEvent& e) override;
    bool hitTest(int x, int y) override; // Only intercept clicks within visible panel
    void buttonClicked(juce::Button* button) override;
    void comboBoxChanged(juce::ComboBox* comboBox) override;
    void sliderValueChanged(juce::Slider* slider) override;
    void show();
    void hide();
    bool isVisible() const { return visible; }
    void refreshDeviceLists(); // Refresh available audio devices
    void updateBpmSlider(float newBpm); // Sync BPM slider with external changes
    void updateTimeSignature(int numerator, int denominator); // Sync time signature combo
    void updateCountInCombo(int beats); // Sync count-in combo with owner.countInBeats
    void updateProjectKey(int keyRoot, juce::String scale); // Sync project key combos
    void updateAccentColor(juce::Colour color); // Recolor combos + controls to the user's accent

    static constexpr int PANEL_WIDTH = 320; // Slightly wider for better spacing
    static constexpr int PANEL_HEIGHT = 880; // Room for time signature + count-in sections

private:
    MainComponent& owner;
    bool visible = false;
    float animationProgress = 0.0f; // 0.0 = hidden, 1.0 = shown
    static constexpr float ANIMATION_SPEED = 0.15f;

    // Base rainbow colors
    std::vector<juce::Colour> baseColors;

    // Audio device selection
    std::unique_ptr<juce::ComboBox> inputDeviceCombo;
    std::unique_ptr<juce::ComboBox> outputDeviceCombo;

    // BPM slider
    std::unique_ptr<juce::Slider> bpmSlider;
    std::unique_ptr<juce::Label> bpmValueLabel;

    // Time signature selector
    std::unique_ptr<juce::ComboBox> timeSignatureCombo;

    // Count-in (metronome pre-roll before record/play) selector
    std::unique_ptr<juce::ComboBox> countInCombo;

    // Overall project key selectors (auto-tune target for future clips)
    std::unique_ptr<juce::ComboBox> keyCombo;
    std::unique_ptr<juce::ComboBox> scaleCombo;

    // Shared styled dropdown look (matches the instrument selector) applied to
    // every ComboBox in this panel. Outlives the combos; cleared in the dtor.
    std::unique_ptr<juce::LookAndFeel> comboLookAndFeel;

    // Layout tracking for section positioning
    mutable float deviceSectionY = 0.0f;
    mutable float bpmSectionY = 0.0f;
    mutable float timeSigSectionY = 0.0f;
    mutable float countInSectionY = 0.0f;
    mutable float keySectionY = 0.0f;

    // Device refresh timer counter (refresh every ~2 seconds when visible)
    int deviceRefreshCounter = 0;
    static constexpr int DEVICE_REFRESH_INTERVAL = 120; // ~2 seconds at 60fps

    void initializeColors();
    juce::Rectangle<float> getColorSwatchBounds(int index, float startY, bool isAccent);
    int getColorSwatchAtPosition(juce::Point<float> pos, float startY, bool isAccent);
};
