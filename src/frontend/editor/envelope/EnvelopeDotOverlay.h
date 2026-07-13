#pragma once

// Defines MainComponent::EnvelopeDotOverlay, extracted verbatim from MainComponent.h.
// Included ONLY from the bottom of editor/core/MainComponent.h, after the
// enclosing class is complete. Do not include directly.

// Full-window pass-through layer that draws the volume-envelope handle DOTS on top of EVERYTHING
// (the clip border, adjacent clips after a cut, and the edit dim), so the far/edge dots stick out
// in FRONT instead of hiding behind the clip edge. Purely visual — never intercepts clicks (the
// dots are grabbed via the waveform, routed through PlayheadOverlay). Active only while
// envelope-editing. Its paint clips to the timeline column so dots never spill over the menu.
class MainComponent::EnvelopeDotOverlay : public juce::Component {
public:
    EnvelopeDotOverlay(MainComponent& parent) : owner(parent) {
        setInterceptsMouseClicks(false, false);   // fully pass-through
    }
    void paint(juce::Graphics& g) override;
private:
    MainComponent& owner;
};
