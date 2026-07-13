#pragma once

// Defines MainComponent::EffectsPanel, extracted verbatim from MainComponent.h.
// Included ONLY from the bottom of editor/core/MainComponent.h, after the
// enclosing class is complete. Do not include directly.

// Effects panel (slide-out, same pattern as Settings/Shortcuts)
class MainComponent::EffectsPanel : public juce::Component, public juce::Timer {
public:
    EffectsPanel(MainComponent& parent);
    ~EffectsPanel() override;
    void paint(juce::Graphics& g) override;
    void resized() override;
    void timerCallback() override;
    void mouseDown(const juce::MouseEvent& e) override;
    void mouseDrag(const juce::MouseEvent& e) override;
    void mouseUp(const juce::MouseEvent& e) override;
    void mouseMove(const juce::MouseEvent& e) override;
    void mouseExit(const juce::MouseEvent& e) override;
    bool hitTest(int x, int y) override;
    void showForClip(size_t trackIndex, int clipIndex, juce::Point<int> screenPos);
    void hide();
    bool isVisible() const { return visible; }
    // Re-sync the open panel's controls to the current clip (e.g. after undo/redo
    // changes the clip's effects under it). Rebuilds sections + relayouts in place.
    void refreshControlsFromClip() { rebuildSections(); resized(); }
    void updateAccentColor(juce::Colour color);
    // Key suggestion (called from MainComponent on the message thread):
    void onKeySuggestion(uint64_t clipId, bool ok, int root, juce::String scale);
    void refreshSuggestionFor(uint64_t clipId);  // re-detect if this clip is shown
    // True when the panel is open AND currently editing the clip with this id.
    // Guards live-preview results so a late render can't reshape a clip the user
    // has since navigated away from.
    bool isEditingClip(uint64_t clipId) const;

    // Normalize button state (loading / applied), driven from MainComponent.
    void setNormalizePending(uint64_t clipId);    // show "Normalizing…" (disabled)
    void clearNormalizePending(uint64_t clipId);  // drop the loading state
    void refreshNormalizeButton(uint64_t clipId); // clear loading + reflect canUnNormalize()
    void updateNormalizeButtonAppearance();        // set text/colour/enabled from current state

    static constexpr int PANEL_WIDTH = 380;
    static constexpr int MAX_PANEL_HEIGHT = 520;
    static constexpr int HEADER_HEIGHT = 58;

private:
    MainComponent& owner;
    bool visible = false;
    float animationProgress = 0.0f;
    static constexpr float ANIMATION_SPEED = 0.15f;

    size_t currentTrackIndex = 0;
    int currentClipIndex = -1;
    juce::String clipName;
    uint64_t normalizePendingClipId = 0;  // clip whose Normalize job is in flight (0 = none)

    juce::Rectangle<float> closeButtonBounds;
    juce::Rectangle<float> copyButtonBounds;
    juce::Rectangle<float> pasteButtonBounds;
    bool closeButtonHovered = false;
    bool copyButtonHovered = false;
    bool pasteButtonHovered = false;
    bool isDragging = false;
    juce::Point<int> dragStartMouseScreen;  // absolute mouse pos at drag start
    juce::Point<int> dragStartPanelPos;     // panel top-left at drag start

    // Debounce for effect edits: each slider change (re)sets this countdown
    // (in 16ms timer frames); the heavy re-render fires once it reaches 0, so
    // dragging during playback stays smooth instead of re-rendering per tick.
    int fxRenderCountdown = 0;
    static constexpr int kFxDebounceFrames = 12;  // ~190ms after the last edit

    // Settle countdown: a short idle after the last slider change triggers one
    // ungated preview render so the at-rest waveform reflects the EXACT final
    // slider value even if the last during-motion enqueue was dropped by the rate
    // gate. Preview and commit share one budget, so this never changes the
    // waveform's resolution — same shape, just the precise final value (~64ms
    // after you stop moving).
    int fxFullPreviewCountdown = 0;
    static constexpr int kFxSettleFrames = 4;  // ~64ms after the last edit

    // Zero-copy dry: snapshot clip.data into a shared_ptr ONCE per gesture and
    // pass the pointer (refcount bump) in every preview job, instead of copying
    // the whole clip per tick. Re-snapshot only when the clip or its content
    // (dataFingerprint) changes.
    std::shared_ptr<const std::vector<float>> currentDrySnapshot;
    uint64_t currentDrySnapshotClipId = 0;
    uint64_t currentDrySnapshotFp = 0;
    // Per-gesture cache of the serialized effects JSON. effectsJson() is the heavy
    // per-tick cost (builds a juce::var tree + JSON::toString); it only changes when
    // a param changes, which fxKey() already tracks. Keyed by fxKey so it rebuilds
    // exactly when params change; reset to 0 on clip switch (showForClip/hide) so a
    // stale string can never cross clips.
    uint64_t lastJsonKey = 0;
    std::string lastJson;
    // Enqueue a live C++ preview render of the current clip. Every preview uses
    // the same budget as the commit, so the render is byte-identical to the baked
    // result regardless of this flag. fullQuality only controls enqueue gating:
    // false (during motion) is rate-gated to ~60 Hz for a smooth scroll;
    // true (settle / drag-end / debounce commit) bypasses the gate so the exact
    // final slider value always lands. No-op when the clip has no previewable
    // effects or speed != 1.0.
    void requestLivePreview(bool fullQuality = false);

    // Undo coalescing: one undo step per edit GESTURE (a continuous slider drag or
    // a single typed value-box commit), not per slider tick. beginFxGesture() pushes
    // a pre-edit snapshot the first time it's called within a gesture; commitEffectNow()
    // resets the flag so the next gesture starts a fresh undo step.
    bool fxGestureSnapshotPushed = false;
    bool clipVolDragging = false;          // true while the clip-volume slider is being dragged
    void beginFxGesture(const char* desc = "Edit effect");

    // Per-effect section: header info + parameter sliders
    struct EffectSection {
        std::shared_ptr<AudioEffect> effect;
        juce::String name;
        size_t effectIndex = 0;
        bool expanded = false;
        std::unique_ptr<EffectSlider> generalSlider;        // simplified single slider (visible when collapsed)
        std::vector<std::unique_ptr<EffectSlider>> sliders;  // detailed sliders (visible when expanded)
        std::unique_ptr<juce::Component> expandButton;
        std::unique_ptr<juce::Label> nameLabel;
        std::unique_ptr<juce::Component> resetButton;       // per-effect reset icon button
    };
    std::vector<std::unique_ptr<EffectSection>> sections;

    // Scrollable content — custom component that paints separators
    class ContentComponent : public juce::Component {
    public:
        EffectsPanel& panel;
        ContentComponent(EffectsPanel& p) : panel(p) {}
        void paint(juce::Graphics& g) override;
    };
    juce::Viewport viewport;
    std::unique_ptr<ContentComponent> contentComponent;

    // Custom expand/collapse arrow button
    class ExpandArrowButton : public juce::Component {
    public:
        bool expanded = false;
        std::function<void()> onClick;
        ExpandArrowButton() { setRepaintsOnMouseActivity(true); }
        void paint(juce::Graphics& g) override {
            auto bounds = getLocalBounds().toFloat().reduced(4.0f);
            juce::Path arrow;
            if (expanded) {
                // Down-pointing triangle
                arrow.addTriangle(bounds.getX(), bounds.getY(),
                                  bounds.getRight(), bounds.getY(),
                                  bounds.getCentreX(), bounds.getBottom());
            } else {
                // Right-pointing triangle
                arrow.addTriangle(bounds.getX(), bounds.getY(),
                                  bounds.getRight(), bounds.getCentreY(),
                                  bounds.getX(), bounds.getBottom());
            }
            g.setColour(isMouseOver() ? juce::Colour(0xffe8e8e8) : juce::Colour(0xff707070));
            g.fillPath(arrow);
        }
        void mouseUp(const juce::MouseEvent& e) override {
            if (getLocalBounds().contains(e.getPosition()) && onClick)
                onClick();
        }
    };

    // Custom reset icon button (curved-arrow vector, matching header style)
    class ResetIconButton : public juce::Component {
    public:
        std::function<void()> onClick;
        ResetIconButton() { setRepaintsOnMouseActivity(true); }
        void paint(juce::Graphics& g) override {
            auto bounds = getLocalBounds().toFloat();
            g.setColour(juce::Colour(0xff2a2a2a).withAlpha(0.5f));  // border
            g.drawRoundedRectangle(bounds.reduced(0.5f), 4.0f, 1.0f);
            if (isMouseOver()) {
                g.setColour(juce::Colour(0xff303030));  // buttonHover
                g.fillRoundedRectangle(bounds.reduced(0.5f), 4.0f);
            }
            EffectsPanel::drawResetGlyph(g, bounds,
                isMouseOver() ? juce::Colour(0xffe8e8e8) : juce::Colour(0xff707070));
        }
        void mouseUp(const juce::MouseEvent& e) override {
            if (getLocalBounds().contains(e.getPosition()) && onClick)
                onClick();
        }
    };

    juce::TextButton resetButton;

    // Per-clip volume row (lives above the effect list)
    std::unique_ptr<juce::Slider> clipVolumeSlider;
    std::unique_ptr<juce::Label> clipVolumeLabel;
    std::unique_ptr<juce::Label> clipVolumeValueLabel;
    std::unique_ptr<juce::TextButton> normalizeButton;   // one-shot loudness normalize (bakes into clip)

    // Per-clip "Key Change" row: re-tunes the clip to a Key+Scale by re-running
    // its conversion (same engine as the global project key). Hidden on Voice
    // tracks (nothing to convert).
    std::unique_ptr<juce::Label> clipKeyLabel;
    std::unique_ptr<juce::ComboBox> keyComboClip;
    std::unique_ptr<juce::ComboBox> scaleComboClip;
    // Shared styled dropdown look (matches the instrument selector) applied to the
    // clip Key/Scale combos. Panel-owned, so it outlives every rebuildSections().
    std::unique_ptr<juce::LookAndFeel> comboLookAndFeel;
    std::unique_ptr<juce::Component> clipKeyResetButton;  // reset the clip's key -> None
    // "Suggested: <key>" + one-click Apply (closest key to the clip's current sound)
    std::unique_ptr<juce::Label> suggestLabel;
    std::unique_ptr<juce::TextButton> suggestApplyButton;
    int suggestedRoot = -1;            // -1 = no suggestion yet
    juce::String suggestedScale = "major";
    // Divider Y positions recorded by resized() (single source of truth) and
    // drawn by ContentComponent::paint, so lines always sit between sections.
    std::vector<int> dividerYs;
    void resetClipKey();               // Key -> None + revert the clip

    void rebuildSections();
    // Set each current-clip effect's `enabled` from its isActive() state.
    // Called after the user edits this clip's effects (slider/reset/paste);
    // NOT on project load, which preserves the saved enabled flags.
    void syncCurrentClipEnabled();
    // Render the clip's effects NOW (used on slider drag-end so the change
    // applies the instant the user lets go, bypassing the debounce).
    void commitEffectNow();
    // When several clips are mass-selected and the current (anchor) clip is one of
    // them, copy the anchor's effect chain onto every other selected clip and
    // re-render each, so the shared panel makes all selected clips identical.
    void propagateEffectsToGroup();
    void resetEffectsToDefaults();
    void resetSingleEffect(size_t index);
    void toggleExpanded(size_t index);
    // Set the section's general + every detailed slider from the effect's current
    // params (dontSendNotification). Used to reflect the general macro on expand and
    // to catch the UI up after an auto-engage.
    void syncSectionControlsFromParams(EffectSection& section);
    int calculateContentHeight() const;

public:
    // Copy/paste this clip's effect chain. Public so MainComponent::keyPressed can
    // route Cmd+C / Cmd+V to effects while the panel is open (header buttons also call these).
    void copyEffectsToClipboard();
    void pasteEffectsFromClipboard();
    // Vector glyph helpers — replace broken Font Awesome fallbacks.
    // Public so sibling panels (e.g. TempoPanel) can reuse the same icons.
    static void drawCopyGlyph(juce::Graphics& g, juce::Rectangle<float> bounds, juce::Colour color);
    static void drawPasteGlyph(juce::Graphics& g, juce::Rectangle<float> bounds, juce::Colour color);
    static void drawResetGlyph(juce::Graphics& g, juce::Rectangle<float> bounds, juce::Colour color);
};
