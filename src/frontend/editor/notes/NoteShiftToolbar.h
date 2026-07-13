#pragma once

// Defines MainComponent::NoteShiftToolbar, extracted verbatim from MainComponent.h.
// Included ONLY from the bottom of editor/core/MainComponent.h, after the
// enclosing class is complete. Do not include directly.

// Tiny floating toolbar shown ONLY while the per-note editor is open: a Down button, a
// current-shift readout, and an Up button that shift EVERY note a full octave at once.
// No global mouse listener — it's shown/hidden purely by the note-editor modal lifecycle
// (toggleNoteEditMode / commitAndClearNoteEditors), so clicking a note never dismisses it.
// setInterceptsMouseClicks + toFront keep its clicks from reaching the dimming overlay
// (whose mouseDown would otherwise exit the editor on any off-clip press).
class MainComponent::NoteShiftToolbar : public juce::Component {
public:
    // Octave = coarse ±12-semitone strip; Semitone = fine ±1 strip. They sit side by side
    // just to the RIGHT of the clip (slotIndex 0 = clip-adjacent SEMI, 1 = OCT to its
    // right). Same class, two instances — guarantees identical behavior.
    enum class Mode { Octave, Semitone };
    NoteShiftToolbar(MainComponent& parent, Mode m, int slot)
        : owner(parent), mode(m), slotIndex(slot) {
        setOpaque(false);
        setInterceptsMouseClicks(true, true);
    }
    void paint(juce::Graphics& g) override;
    void mouseMove(const juce::MouseEvent& e) override;
    void mouseExit(const juce::MouseEvent&) override {
        if (downHovered || upHovered) { downHovered = upHovered = false; repaint(); }
    }
    void mouseDown(const juce::MouseEvent& e) override;
    // Only "on" the strip inside the track-lane band, so where it ducks behind the top bar it's
    // transparent to clicks (they reach the transport buttons). Out-of-line: needs owner.trackViewport.
    bool hitTest(int x, int y) override;
    void show(size_t trackIndex, int clipIndex);  // anchor to the clip's top-right corner + reveal
    void hide();
    void refresh();                                // recompute readout + enable state, repaint
    bool isShown() const { return shown; }

    // Full-height vertical strip pinned just to the RIGHT of the edited clip (clamped
    // into the clips area): an "OCT" caption, an up arrow, a signed "+N" shift readout,
    // then a down arrow. PANEL_HEIGHT is only a fallback — show() sizes it to the lane.
    static constexpr int PANEL_WIDTH = 40;
    static constexpr int PANEL_HEIGHT = 116;

    static constexpr int SLOT_GAP = 4;  // horizontal gap between adjacent strips

private:
    MainComponent& owner;
    Mode mode = Mode::Octave;
    int slotIndex = 0;  // 0 = clip-adjacent (SEMI); each higher slot sits one strip-width right (OCT)
    bool shown = false;
    size_t currentTrackIndex = 0;
    int currentClipIndex = -1;
    juce::Rectangle<float> downButtonBounds, upButtonBounds;  // set in paint, used in mouseDown
    bool downHovered = false, upHovered = false;
};
