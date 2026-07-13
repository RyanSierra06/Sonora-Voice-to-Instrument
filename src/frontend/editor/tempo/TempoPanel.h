#pragma once

// Defines MainComponent::TempoPanel, extracted verbatim from MainComponent.h.
// Included ONLY from the bottom of editor/core/MainComponent.h, after the
// enclosing class is complete. Do not include directly.

// Compact panel styled exactly like EffectsPanel for setting a clip's tempo (BPM).
// The clip is only resized when the slider is released (deferred apply) to avoid
// time-stretching on every drag frame.
class MainComponent::TempoPanel : public juce::Component {
public:
    TempoPanel(MainComponent& parent) : owner(parent) {
        setOpaque(false);
        setInterceptsMouseClicks(true, true);
    }
    ~TempoPanel() override {
        // If destroyed while visible, drop the global listener to avoid a dangling pointer.
        juce::Desktop::getInstance().removeGlobalMouseListener(this);
    }
    void paint(juce::Graphics& g) override;
    void resized() override;
    void mouseDown(const juce::MouseEvent& e) override;
    void mouseDrag(const juce::MouseEvent& e) override;
    void mouseUp(const juce::MouseEvent& e) override;
    void mouseMove(const juce::MouseEvent& e) override;
    void mouseExit(const juce::MouseEvent& e) override;
    bool hitTest(int x, int y) override;
    void showForClip(size_t trackIndex, int clipIndex, juce::Point<int> screenPos);
    void hide();
    bool isVisible() const { return visible; }

    static constexpr int PANEL_WIDTH = 360;
    static constexpr int HEADER_HEIGHT = 50;
    static constexpr int PANEL_HEIGHT = HEADER_HEIGHT + 60;

private:
    void commit();  // apply the current slider value to the clip (the heavy, one-shot op)
    void copyTempo();   // store this clip's speed ratio on the shared tempo clipboard
    void pasteTempo();  // apply the clipboard ratio to this clip
    void resetTempo();  // snap this clip back to its base (1x) tempo

    MainComponent& owner;
    bool visible = false;
    size_t currentTrackIndex = 0;
    int currentClipIndex = -1;
    juce::String clipName;
    float baseTempo = 120.0f;

    std::unique_ptr<EffectSlider> tempoSlider;
    bool sliderDragging = false;
    // True once a live drag has actually moved the tempo (and pushed the single
    // per-gesture undo). Keeps a bare click on the thumb from creating an undo entry
    // or committing the heavy stretch for a no-op.
    bool dragChangedTempo = false;

    juce::Rectangle<float> closeButtonBounds;
    juce::Rectangle<float> copyButtonBounds, pasteButtonBounds, resetButtonBounds;
    bool closeButtonHovered = false;
    bool copyButtonHovered = false, pasteButtonHovered = false, resetButtonHovered = false;
    bool isDragging = false;
    juce::Point<int> dragStartMouseScreen;  // absolute mouse pos at drag start
    juce::Point<int> dragStartPanelPos;     // panel top-left at drag start
};
