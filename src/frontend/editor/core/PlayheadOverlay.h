#pragma once

// Defines MainComponent::PlayheadOverlay, extracted verbatim from MainComponent.h.
// Included ONLY from the bottom of editor/core/MainComponent.h, after the
// enclosing class is complete. Do not include directly.

// Playhead overlay - draws on top of tracks
class MainComponent::PlayheadOverlay : public juce::Component {
public:
    PlayheadOverlay(MainComponent& parent) : owner(parent) {
        // Don't intercept clicks by default - let them pass through to tracks
        setInterceptsMouseClicks(false, false);
    }
    void paint(juce::Graphics& g) override;
    void mouseDown(const juce::MouseEvent& e) override;
    void mouseDrag(const juce::MouseEvent& e) override;
    void mouseUp(const juce::MouseEvent& e) override;
    void mouseWheelMove(const juce::MouseEvent& e, const juce::MouseWheelDetails& wheel) override;

    // DAW-style count-in: when active, paint() draws a big centered countdown number.
    void setCountIn(bool active, int number) {
        countInShowing = active;
        countInNumber = number;
        repaint();
    }

    // Perf: during steady-state playback only the thin playhead line + triangle move, but
    // this overlay is transparent and covers the whole arrangement — a full repaint() forces
    // every clip beneath it to redraw 60x/sec. Instead repaint only the narrow strips at the
    // old and new playhead X, leaving the clips behind untouched. Falls back to a full repaint
    // while count-in / marquee / group-drag are drawing large dynamic regions.
    void repaintPlayheadStrip();

    // Intercept clicks so the playhead updates, EXCEPT over the track viewport's
    // scrollbars - those clicks/drags must fall through to the scrollbars,
    // otherwise this overlay swallows them and moves the playhead instead.
    bool hitTest(int x, int y) override {
        const juce::Point<int> p(x, y);
        auto overScrollBar = [this, p](juce::ScrollBar& sb) {
            return sb.isVisible() && sb.getLocalBounds().contains(sb.getLocalPoint(this, p));
        };
        if (overScrollBar(owner.trackViewport.getHorizontalScrollBar())) return false;
        if (overScrollBar(owner.trackViewport.getVerticalScrollBar()))   return false;
        return true;   // otherwise intercept so the playhead always updates
    }
private:
    MainComponent& owner;
    bool dragging = false;
    int lastPlayheadPixelX = -100000; // last drawn playhead X; drives the strip repaint (kept in sync by paint())

    // Count-in overlay state (set via setCountIn)
    bool countInShowing = false;
    int countInNumber = 0;

    // Group-drag (mass-select move) arming + live-preview state, local to the overlay.
    // Armed when the user presses on a clip that's part of a multi-selection; becomes
    // an actual group move once the cursor crosses the drag threshold.
    bool groupArmed = false;
    int groupStartContentX = 0;   // sample-pixel X at press (scroll-independent)
    int groupStartContentY = 0;   // container Y at press
    int groupMinOrigStart = 0;    // group-level clamp inputs (computed at arm time)
    int groupMinSrcTrack = 0;
    int groupMaxSrcTrack = 0;
    int groupPreviewTimeDelta = 0;  // clamped deltas the ghost is drawn with
    int groupPreviewTrackDelta = 0;
    void beginMarquee(const juce::MouseEvent& e);
};
