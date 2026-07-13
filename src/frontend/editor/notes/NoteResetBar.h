#pragma once

// Defines MainComponent::NoteResetBar, extracted verbatim from MainComponent.h.
// Included ONLY from the bottom of editor/core/MainComponent.h, after the
// enclosing class is complete. Do not include directly.

// Horizontal reset bar anchored to the edited clip's TOP edge, right-aligned so its right
// end meets the SEMI strip's left edge — i.e. grouped with the OCT/SEMI rail, OFF the
// waveform/note content. Renders one chip per resettable axis (per-note pitch edits / octave
// shift / semitone shift); hidden entirely when nothing is resettable. Same clip-anchored,
// above-the-dim approach as NoteShiftToolbar so it rides scroll and stays clickable.
class MainComponent::NoteResetBar : public juce::Component {
public:
    enum class Kind { Notes, Octave, Semitone };
    explicit NoteResetBar(MainComponent& parent) : owner(parent) {
        setOpaque(false);
        setInterceptsMouseClicks(true, true);
    }
    void paint(juce::Graphics& g) override;
    void mouseMove(const juce::MouseEvent& e) override;
    void mouseDown(const juce::MouseEvent& e) override;
    void mouseExit(const juce::MouseEvent&) override {
        if (hoveredChip >= 0) { hoveredChip = -1; repaint(); }
    }
    bool hitTest(int x, int y) override;   // click-through where the chip ducks behind the chrome
    void show(size_t trackIndex, int clipIndex);  // re-evaluate chips, anchor + reveal if any
    void hide();
    void refresh();                               // re-evaluate visibility + repaint
    bool isShown() const { return shown; }

    static constexpr int BAR_HEIGHT = 28;
    static constexpr int CHIP_GAP = 5;       // gap between adjacent chips
private:
    struct Chip { Kind kind; juce::String label; juce::Rectangle<float> bounds; };
    // Recompute which chips apply to the current clip + their widths (text-sized). Returns
    // the total bar width. Used by both show() (to size/anchor) and paint() (to draw).
    float layoutChips(std::vector<Chip>& out) const;

    MainComponent& owner;
    bool shown = false;
    int hoveredChip = -1;  // index into the chip list, or -1
    size_t currentTrackIndex = 0;
    int currentClipIndex = -1;
};
