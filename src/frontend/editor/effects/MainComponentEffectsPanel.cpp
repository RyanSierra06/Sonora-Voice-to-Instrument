#include "editor/core/MainComponent.h"
#include "app/ViewManager.h"
#include "project/ProjectManager.h"
#include "common/ColorPalette.h"
#include "common/TitleLogo.h"
#include "editor/effects/FLStudioEffectsDialog.h"
#include "fx/effects/ReverbEffect.h"
#include "fx/effects/DelayEffect.h"
#include "fx/effects/PitchShiftEffect.h"
#include "fx/effects/CompressorEffect.h"
#include "fx/effects/EqualizerEffect.h"
#include "fx/effects/ChorusEffect.h"
#include "fx/effects/DistortionEffect.h"
#include "fx/effects/FilterEffect.h"
#include "fx/effects/LimiterEffect.h"
#include "fx/effects/NoiseGateEffect.h"
#include "fx/CppFxChain.h"
#include <signalsmith-stretch.h>
#include <juce_gui_basics/juce_gui_basics.h>
#include <portaudio.h>
#include <algorithm>
#include <cmath>
#include <iomanip>
#include <sstream>
#include <functional>
#include "editor/internal/EditorColors.h"
#include "editor/internal/AudioMath.h"
#include "editor/internal/FadeGeometry.h"
#include "editor/internal/FxNames.h"
#include "editor/internal/DAWLookAndFeel.h"

void MainComponent::EffectsPanel::updateNormalizeButtonAppearance() {
    if (!normalizeButton) return;
    const bool haveClip = currentClipIndex >= 0 && currentTrackIndex < owner.tracks.size() &&
                          currentClipIndex < static_cast<int>(owner.tracks[currentTrackIndex].clips.size());
    if (!haveClip) {
        normalizeButton->setButtonText("Normalize");
        normalizeButton->setEnabled(true);
        normalizeButton->setColour(juce::TextButton::buttonColourId, DAWColors::button);
        normalizeButton->setColour(juce::TextButton::textColourOffId, DAWColors::text);
        return;
    }
    const auto& clip = owner.tracks[currentTrackIndex].clips[currentClipIndex];
    const bool pending = normalizePendingClipId != 0 && normalizePendingClipId == clip.clipId;
    if (pending) {
        normalizeButton->setButtonText("Normalizing...");
        normalizeButton->setEnabled(false);
        normalizeButton->setColour(juce::TextButton::buttonColourId, DAWColors::button);
        normalizeButton->setColour(juce::TextButton::textColourOffId, DAWColors::textDim);
    } else if (clip.canUnNormalize()) {
        // Currently normalized -> the button reverts it (accent = "in effect").
        normalizeButton->setButtonText("Un-Normalize");
        normalizeButton->setEnabled(true);
        normalizeButton->setColour(juce::TextButton::buttonColourId, owner.getAccentColor());
        normalizeButton->setColour(juce::TextButton::textColourOffId, DAWColors::background);
    } else {
        normalizeButton->setButtonText("Normalize");
        normalizeButton->setEnabled(true);
        normalizeButton->setColour(juce::TextButton::buttonColourId, DAWColors::button);
        normalizeButton->setColour(juce::TextButton::textColourOffId, DAWColors::text);
    }
}

void MainComponent::EffectsPanel::setNormalizePending(uint64_t clipId) {
    normalizePendingClipId = clipId;
    updateNormalizeButtonAppearance();
}

void MainComponent::EffectsPanel::clearNormalizePending(uint64_t clipId) {
    if (normalizePendingClipId == clipId) {
        normalizePendingClipId = 0;
        updateNormalizeButtonAppearance();
    }
}

void MainComponent::EffectsPanel::refreshNormalizeButton(uint64_t clipId) {
    if (normalizePendingClipId == clipId) normalizePendingClipId = 0;
    updateNormalizeButtonAppearance();
}

// ===== EffectsPanel implementation =====

MainComponent::EffectsPanel::EffectsPanel(MainComponent& parent) : owner(parent) {
    setOpaque(false);
    // Render directly (no image cache). A buffered, translucent component leaves a
    // ghost/double-image trail when dragged — render straight so the panel moves
    // cleanly. Its paint is just a rounded rect + a few header glyphs (cheap), and
    // child controls translate with the panel rather than re-rendering.
    setInterceptsMouseClicks(true, true);
    startTimer(16);

    // Reset button with redo icon
    resetButton.setButtonText("");
    resetButton.setColour(juce::TextButton::buttonColourId, juce::Colours::transparentBlack);
    resetButton.setColour(juce::TextButton::buttonOnColourId, juce::Colours::transparentBlack);
    resetButton.onClick = [this]() {
        resetEffectsToDefaults();
    };
    addAndMakeVisible(resetButton);

    // Content component inside viewport for scrolling
    contentComponent = std::make_unique<ContentComponent>(*this);
    viewport.setViewedComponent(contentComponent.get(), false);
    viewport.setScrollBarsShown(true, false);
    viewport.getVerticalScrollBar().setColour(juce::ScrollBar::thumbColourId, owner.getAccentColor().withAlpha(0.5f));
    viewport.getVerticalScrollBar().setColour(juce::ScrollBar::trackColourId, juce::Colours::transparentBlack);
    addAndMakeVisible(viewport);

}

MainComponent::EffectsPanel::~EffectsPanel() {
    // Detach the shared LookAndFeel from the clip combos before they're destroyed.
    if (keyComboClip)   keyComboClip->setLookAndFeel(nullptr);
    if (scaleComboClip) scaleComboClip->setLookAndFeel(nullptr);
    // Belt-and-braces: hide() also removes the listener, but if the panel is
    // destroyed while visible we'd otherwise leave a dangling listener pointer.
    juce::Desktop::getInstance().removeGlobalMouseListener(this);
}

void MainComponent::EffectsPanel::showForClip(size_t trackIndex, int clipIndex, juce::Point<int> screenPos) {
    if (trackIndex >= owner.tracks.size() || clipIndex < 0 ||
        clipIndex >= static_cast<int>(owner.tracks[trackIndex].clips.size())) {
        return;
    }

    // Switching the panel to a (possibly different) clip: cancel a pending live
    // preview so a late result for the previous clip is never wasted. (Results are
    // also routed by clipId and guarded by isEditingClip()/previewKey, so this is
    // purely an optimisation.) Drop the per-gesture dry snapshot + base mix so they
    // rebuild for the new clip.
    if (owner.previewProcessor) owner.previewProcessor->cancel();
    currentDrySnapshot.reset();
    lastJsonKey = 0;                    // drop the per-gesture JSON cache
    owner.invalidatePreviewBaseMix();

    currentTrackIndex = trackIndex;
    currentClipIndex = clipIndex;
    clipName = owner.tracks[trackIndex].clips[clipIndex].name;

    rebuildSections();

    // Pin the clip's drawn waveform to the STABLE committed shape on (re-)open so it
    // can't briefly "shift" before settling. displayWaveform() draws preview > committed
    // fxDisplay > dry; a lingering preview buffer (slightly different / from an old
    // gesture) or a stale/empty fxDisplay would flash on the first painted frame.
    {
        auto& openClip = owner.tracks[trackIndex].clips[clipIndex];
        if (openClip.hasActiveEffects()) {
            if (openClip.fxCurrent()) {
                // The committed wet is up to date -> drop any transient preview so the
                // stable fxDisplay is the SOLE driver of the shape (no preview flash).
                // If a stale preview was actually lingering, repaint the clip's waveform
                // once so it snaps straight to the committed shape (no "shift around").
                const bool hadPreview = openClip.fxPreviewActive;
                openClip.clearFxPreview();
                if (hadPreview && trackIndex < owner.trackLanes.size() && owner.trackLanes[trackIndex])
                    if (auto* w = owner.trackLanes[trackIndex]->getWaveformComponent()) w->repaint();
            } else {
                // Committed render isn't current for these params (a param changed since
                // the last bake, or a STALE-DROP left it un-baked). Keep any existing
                // preview (avoid a dry flash) and kick one HQ render so fxDisplay
                // converges; its onJobComplete repaints + clears the preview.
                owner.requestClipEffectRender(trackIndex, clipIndex);
            }
        }
    }

    // Detect the closest key now (instant, in-process) so the suggestion row is
    // present before we size the panel — it shows immediately, no async lag.
    owner.requestKeySuggestion(trackIndex, clipIndex);

    // Calculate dynamic panel height
    int contentHeight = calculateContentHeight();
    int panelHeight = juce::jmin(HEADER_HEIGHT + contentHeight + 10, MAX_PANEL_HEIGHT);

    // Position panel: X centered on click, Y below the clip's track
    auto localPos = owner.getLocalPoint(nullptr, screenPos);
    int x = localPos.x - PANEL_WIDTH / 2;
    int y;
    if (trackIndex < owner.trackLanes.size()) {
        auto trackScreenBottom = owner.trackLanes[trackIndex]->getScreenBounds().getBottom();
        auto localBottom = owner.getLocalPoint(nullptr, juce::Point<int>(0, trackScreenBottom));
        y = localBottom.y + 4;
    } else {
        y = localPos.y;
    }

    // Clamp to stay within the window bounds
    x = juce::jlimit(0, juce::jmax(0, owner.getWidth() - PANEL_WIDTH), x);
    y = juce::jlimit(0, juce::jmax(0, owner.getHeight() - panelHeight), y);

    setBounds(x, y, PANEL_WIDTH, panelHeight);

    visible = true;
    animationProgress = 1.0f;
    setVisible(true);
    toFront(false);

    // Listen for clicks anywhere in the app so we can dismiss when the user
    // clicks outside the panel. Idempotent: remove first in case the panel
    // was already showing for a different clip.
    juce::Desktop::getInstance().removeGlobalMouseListener(this);
    juce::Desktop::getInstance().addGlobalMouseListener(this);
}

void MainComponent::EffectsPanel::refreshSuggestionFor(uint64_t clipId) {
    if (!visible || currentClipIndex < 0 || currentTrackIndex >= owner.tracks.size())
        return;
    if (static_cast<size_t>(currentClipIndex) >= owner.tracks[currentTrackIndex].clips.size())
        return;
    if (owner.tracks[currentTrackIndex].clips[currentClipIndex].clipId != clipId)
        return;  // panel moved to a different clip; ignore
    owner.requestKeySuggestion(currentTrackIndex, currentClipIndex);
}

void MainComponent::EffectsPanel::onKeySuggestion(uint64_t clipId, bool ok, int root, juce::String scale) {
    if (currentClipIndex < 0 || currentTrackIndex >= owner.tracks.size()) return;
    if (static_cast<size_t>(currentClipIndex) >= owner.tracks[currentTrackIndex].clips.size()) return;
    if (owner.tracks[currentTrackIndex].clips[currentClipIndex].clipId != clipId) return;  // stale

    if (!ok || root < 0 || root > 11) {
        suggestedRoot = -1;
        if (suggestLabel) suggestLabel->setVisible(false);
        if (suggestApplyButton) suggestApplyButton->setVisible(false);
        resized();  // reflow without the suggestion row
        return;
    }
    suggestedRoot = root;
    suggestedScale = (scale == "minor") ? "minor" : "major";
    static const char* kNote[] = {"C", "C#", "D", "D#", "E", "F",
                                  "F#", "G", "G#", "A", "A#", "B"};
    juce::String name = juce::String(kNote[root]) + " " + suggestedScale;
    if (suggestLabel) {
        suggestLabel->setText("Suggested: " + name, juce::dontSendNotification);
        suggestLabel->setVisible(true);
    }
    if (suggestApplyButton) suggestApplyButton->setVisible(true);
    resized();  // the suggestion arrived async after layout -> reflow to show it
}

void MainComponent::EffectsPanel::hide() {
    // Flush a still-pending debounced edit so closing the menu never loses an
    // un-committed effect change (e.g. drag the general slider, then instantly
    // close before the ~190ms debounce fires). commitEffectNow -> requestClipEffectRender
    // is idempotent (no-ops when fxCurrent()/no active effects).
    if (fxRenderCountdown > 0) commitEffectNow();
    isDragging = false;
    juce::Desktop::getInstance().removeGlobalMouseListener(this);
    // Stop any pending live-preview render. The current preview buffer is left in
    // place so the clip doesn't flash back to dry during the HQ render kicked at
    // commit — onJobComplete clears it when the final wet lands.
    if (owner.previewProcessor) owner.previewProcessor->cancel();
    currentDrySnapshot.reset();
    lastJsonKey = 0;                    // drop the per-gesture JSON cache
    owner.invalidatePreviewBaseMix();
    visible = false;
    animationProgress = 0.0f;
    setVisible(false);
}

void MainComponent::EffectsPanel::updateAccentColor(juce::Colour color) {
    viewport.getVerticalScrollBar().setColour(juce::ScrollBar::thumbColourId, color.withAlpha(0.5f));
    viewport.getVerticalScrollBar().repaint();
    if (currentClipIndex >= 0) {
        rebuildSections();
    }
}

void MainComponent::EffectsPanel::syncCurrentClipEnabled() {
    if (currentClipIndex < 0 || currentTrackIndex >= owner.tracks.size() ||
        currentClipIndex >= static_cast<int>(owner.tracks[currentTrackIndex].clips.size())) {
        return;
    }
    // Recompute each effect's enabled flag from its parameters. Only ever called
    // from panel edits (slider/reset/paste), so loaded projects keep their saved
    // enabled state and untouched effects stay off.
    auto& clip = owner.tracks[currentTrackIndex].clips[currentClipIndex];
    for (auto& e : clip.effects)
        if (e) e->enabled = e->isActive();
}

// Make every other clip in the mass-selection identical to the anchor (the clip the
// panel is editing). Copies the anchor's effect chain (deep-copied for independent
// shared_ptrs) onto each selected clip and re-renders it. No-op unless a multi-selection
// is active and includes the anchor — so normal single-clip editing is unaffected.
void MainComponent::EffectsPanel::propagateEffectsToGroup() {
    if (owner.selectedClipIds.size() <= 1) return;
    if (currentClipIndex < 0 || currentTrackIndex >= owner.tracks.size()) return;
    if (currentClipIndex >= static_cast<int>(owner.tracks[currentTrackIndex].clips.size())) return;

    const uint64_t anchorId = owner.tracks[currentTrackIndex].clips[currentClipIndex].clipId;
    if (owner.selectedClipIds.count(anchorId) == 0) return;

    // Snapshot the anchor's effect chain once (shared_ptr list copied by value).
    std::vector<std::shared_ptr<AudioEffect>> srcEffects =
        owner.tracks[currentTrackIndex].clips[currentClipIndex].effects;

    for (size_t t = 0; t < owner.tracks.size(); ++t) {
        for (size_t i = 0; i < owner.tracks[t].clips.size(); ++i) {
            auto& c = owner.tracks[t].clips[i];
            if (c.clipId == anchorId) continue;
            if (owner.selectedClipIds.count(c.clipId) == 0) continue;
            AudioClip tmp;
            tmp.effects = srcEffects;
            tmp.deepCopyEffects();          // clone so each clip owns independent effect objects
            c.effects = std::move(tmp.effects);
            owner.rebuildPlayerEffects(t, static_cast<int>(i));
        }
    }
}

void MainComponent::EffectsPanel::beginFxGesture(const char* desc) {
    // Push ONE pre-edit undo snapshot at the start of a gesture (idempotent within the
    // gesture via the flag). Must run BEFORE the effect param / clip volume is mutated so
    // undo reverts to the true pre-edit state. The flag is reset by commitEffectNow()
    // (effect edits) or the clip-volume drag-end / atomic handlers.
    if (fxGestureSnapshotPushed) return;
    if (currentClipIndex < 0 || currentTrackIndex >= owner.tracks.size()
        || currentClipIndex >= static_cast<int>(owner.tracks[currentTrackIndex].clips.size()))
        return;
    owner.saveUndoState(desc);
    fxGestureSnapshotPushed = true;
}

bool MainComponent::EffectsPanel::isEditingClip(uint64_t clipId) const {
    if (!visible) return false;
    if (currentClipIndex < 0 || currentTrackIndex >= owner.tracks.size()) return false;
    if (currentClipIndex >= static_cast<int>(owner.tracks[currentTrackIndex].clips.size())) return false;
    return owner.tracks[currentTrackIndex].clips[currentClipIndex].clipId == clipId;
}

void MainComponent::EffectsPanel::requestLivePreview(bool fullQuality) {
    if (!owner.previewProcessor) return;
    if (currentClipIndex < 0 || currentTrackIndex >= owner.tracks.size()) return;
    if (currentClipIndex >= static_cast<int>(owner.tracks[currentTrackIndex].clips.size())) return;
    auto& clip = owner.tracks[currentTrackIndex].clips[currentClipIndex];

    // The preview renders on the post-stretch playback buffer (like the HQ wet), so it
    // applies at ANY tempo. Nothing to preview with no active effects / no audio: drop
    // any stale preview so it can't linger.
    if (!clip.hasActiveEffects() || clip.getPlaybackData().empty()) {
        clip.clearFxPreview();
        return;
    }

    // No rate gate: every fresh slider position enqueues immediately so the waveform
    // tracks with no perceptible lag (like the volume slider repainting on each move).
    // The worker is single-slot coalescing, so even an ungated fast drag never backs
    // up — only the newest params are ever rendered, and a fast flick to the end shows
    // the final shape as soon as one render completes. (fullQuality still tags the
    // settle/commit requests so they render the exact final value; see below.)

    // Choose the dry source: at normal speed with an original take, snapshot the FULL take
    // (like the committed full-take render) so the preview matches the commit AND reveals
    // effects as the clip is extended; otherwise the post-stretch window (stretched / no
    // original). The result handler windows a full-take preview back to the current view.
    const std::vector<float>* fullPtr = nullptr;
    if (clip.isSpeedNormal() && clip.hasOriginalState() && !clip.normalizeRequested) {
        const std::vector<float>& f = owner.clipExtendableSource(clip, currentTrackIndex);
        if (!f.empty()) fullPtr = &f;
    }
    const bool useFull = (fullPtr != nullptr);
    const std::vector<float>& src = useFull ? *fullPtr : clip.getPlaybackData();

    // Snapshot the dry audio ONCE per gesture (when the clip or its content changes), then
    // share the pointer with every job — no per-tick copy. Refresh the snapshot when the
    // source content, the tempo (cheap->HQ swap), or the full-vs-window choice changes.
    const uint64_t fp = useFull ? AudioClip::fingerprintOf(src) : clip.dataFingerprint();
    const uint64_t srcKey = fp
        ^ (static_cast<uint64_t>(std::llround(clip.playbackSpeed * 1000.0)) * 0x9e3779b97f4a7c15ULL)
        ^ (clip.speedIsHQ ? 0xD1B54A32D192ED03ULL : 0ULL)
        ^ (useFull ? 0xC2B2AE3D27D4EB4FULL : 0ULL);
    if (!currentDrySnapshot || currentDrySnapshotClipId != clip.clipId || currentDrySnapshotFp != srcKey) {
        currentDrySnapshot = std::make_shared<const std::vector<float>>(src);
        currentDrySnapshotClipId = clip.clipId;
        currentDrySnapshotFp = srcKey;
    }

    // Key for stale routing + preview==commit parity: keyed on the SAME fingerprint the
    // commit uses (full-take fp when useFull, else the window). Cache the heavy
    // effectsJson() serialization by it so a slider drag serializes once and reuses it.
    const uint64_t key = clip.fxKey(fp);
    if (key != lastJsonKey || lastJson.empty()) {
        lastJson = clip.effectsJson().toStdString();
        lastJsonKey = key;
    }

    LiveFxPreviewProcessor::Job job;
    job.clipId      = clip.clipId;
    job.previewKey  = key;
    job.dryData     = currentDrySnapshot;          // shared (no copy) mono dry
    job.effectsJson = lastJson;
    job.sampleRate  = 44100;
    job.trackIdx    = currentTrackIndex;           // O(1) result-routing hints
    job.clipIdx     = currentClipIndex;
    job.fullQuality = fullQuality;                 // fast (motion) vs full (settle/commit)
    owner.previewProcessor->queuePreview(std::move(job));
}

void MainComponent::EffectsPanel::commitEffectNow() {
    // Fired on slider drag-end (and the debounce timer): apply the change
    // immediately (cancel the pending debounce) so the clip re-renders the moment
    // the user releases the slider, and persist it so the effect survives a
    // project close/reopen (like a converted instrument).
    syncCurrentClipEnabled();
    fxRenderCountdown = 0;
    // Force a live preview of the EXACT final params (bypassing the rate gate) so
    // releasing the slider shows the settled result in a few ms instead of waiting
    // for the ~1-2s HQ render below — which then snaps in over the preview.
    requestLivePreview(true);
    owner.invalidatePreviewBaseMix();   // gesture over -> drop the cached base mix
    owner.rebuildPlayerEffects(currentTrackIndex, currentClipIndex);
    propagateEffectsToGroup();   // mass-select: make all selected clips identical
    fxGestureSnapshotPushed = false;   // gesture done -> next edit starts a fresh undo step
    owner.scheduleProjectAutoSave();
    // Visible feedback: effects render in the background (no live preview), so tell
    // the user something is happening and that the result is heard on playback.
    if (owner.statusLabel) {
        const bool live = owner.playing || owner.recording;
        owner.statusLabel->setText(live ? "Applying effects\xe2\x80\xa6"
                                        : "Applying effects\xe2\x80\xa6 press Play to hear",
                                   juce::dontSendNotification);
        owner.statusLabel->setColour(juce::Label::textColourId, owner.getAccentColor());
    }
}

void MainComponent::EffectsPanel::timerCallback() {
    if (!visible && animationProgress > 0.0f) {
        animationProgress = 0.0f;
        setVisible(false);
    }

    // Settle: shortly after the last edit, render one preview that bypasses the rate
    // gate so the at-rest waveform reflects the EXACT final slider value even if the
    // last during-motion enqueue was gated out. Preview and commit share one budget,
    // so this never changes the waveform's resolution — same shape, just the precise
    // final value. Fires before the commit debounce below.
    if (fxFullPreviewCountdown > 0 && --fxFullPreviewCountdown == 0) {
        requestLivePreview(/*fullQuality=*/true);
    }

    // Debounced effect render: fire once the user has paused editing (covers
    // value-box / keyboard edits that don't emit a slider drag-end).
    if (fxRenderCountdown > 0 && --fxRenderCountdown == 0) {
        commitEffectNow();
    }
}

bool MainComponent::EffectsPanel::hitTest(int x, int y) {
    return getLocalBounds().contains(x, y);
}

void MainComponent::EffectsPanel::mouseDown(const juce::MouseEvent& e) {
    // If one of our Key/Scale dropdowns is open, the click is landing on its
    // popup — a separate Desktop window, so e.eventComponent isn't a descendant
    // of this panel. Don't mistake that for a click-away dismiss; let the combo
    // commit its selection and keep the panel open.
    if ((keyComboClip && keyComboClip->isPopupActive()) ||
        (scaleComboClip && scaleComboClip->isPopupActive())) {
        return;
    }

    // Global-listener path: e.eventComponent is the component that actually
    // received the click. If it's not this panel or one of its descendants,
    // the user clicked off the panel and we should dismiss.
    const bool clickInsidePanel =
        e.eventComponent == this ||
        (e.eventComponent != nullptr && isParentOf(e.eventComponent));
    if (!clickInsidePanel) {
        // Don't dismiss on right-click — that opens the clip context menu,
        // which may switch the panel's active clip rather than close it.
        if (e.mods.isRightButtonDown()) return;
        owner.markTransientDismissed();  // first press only closes the panel (see buttonClicked)
        hide();
        return;
    }

    // We're here via the global listener and the click hit a descendant
    // (resetButton, a slider, etc.). e.position is in *that child's* coord
    // space, so running the closeButtonBounds / copy / paste checks below
    // would give false positives — bail out and let the child handle it.
    if (e.eventComponent != this) return;

    // Check if close button was clicked
    if (closeButtonBounds.contains(e.position)) {
        hide();
        return;
    }
    // Check if copy button was clicked
    if (copyButtonBounds.contains(e.position)) {
        copyEffectsToClipboard();
        return;
    }
    // Check if paste button was clicked
    if (pasteButtonBounds.contains(e.position)) {
        pasteEffectsFromClipboard();
        return;
    }

    // Start dragging — only when grabbing the header background. Child controls
    // (sliders/reset/copy/paste) arrive with e.eventComponent != this and already
    // returned above, so they can never start a panel drag.
    if (e.position.y < HEADER_HEIGHT) {
        isDragging = true;
        // Anchor to the real desktop cursor (absolute, component-independent), NOT
        // e.getScreenPosition() — see mouseDrag for why.
        dragStartMouseScreen = juce::Desktop::getInstance().getMousePosition();
        dragStartPanelPos    = getBounds().getPosition(); // fixed for the drag
    }
}

void MainComponent::EffectsPanel::mouseDrag(const juce::MouseEvent& e) {
    // Only move the panel for drags that originated on the panel header itself.
    // During a slider/button drag the global listener reports e.eventComponent ==
    // that child, so the panel stays put even if isDragging were somehow stale.
    if (isDragging && e.eventComponent == this) {
        // Drive the move from the REAL desktop cursor position, not
        // e.getScreenPosition(). The panel is a global mouse listener, so this
        // handler runs twice per event (normal dispatch + global-listener path).
        // e.getScreenPosition() is recomputed as eventComponent->localPointToGlobal,
        // so after the first delivery moves the panel, the second delivery sees a
        // shifted value and overshoots — the subtle back-and-forth ricochet.
        // Desktop::getMousePosition() is absolute and component-independent, so both
        // deliveries compute the same target and the second becomes a no-op.
        auto delta = juce::Desktop::getInstance().getMousePosition() - dragStartMouseScreen;
        int newX = dragStartPanelPos.x + delta.x;
        int newY = dragStartPanelPos.y + delta.y;

        // Clamp to owner bounds
        newX = juce::jlimit(0, juce::jmax(0, owner.getWidth() - PANEL_WIDTH), newX);
        newY = juce::jlimit(0, juce::jmax(0, owner.getHeight() - getHeight()), newY);

        setTopLeftPosition(newX, newY);
    }
}

void MainComponent::EffectsPanel::mouseUp(const juce::MouseEvent&) {
    // Always clear the drag state so it can never get stuck "on" and hijack a
    // later slider/button interaction into moving the whole panel.
    isDragging = false;
}

void MainComponent::EffectsPanel::mouseMove(const juce::MouseEvent& e) {
    bool wasCloseHovered = closeButtonHovered;
    bool wasCopyHovered = copyButtonHovered;
    bool wasPasteHovered = pasteButtonHovered;

    // This is a global mouse listener, so e.eventComponent is often a child and
    // e.position is in THAT child's coordinate space. Map the real cursor into
    // panel-local coords so the header-button hit tests are always consistent —
    // otherwise the hover flags thrash and the copy/paste icons flicker.
    auto local = getLocalPoint(nullptr, e.getScreenPosition()).toFloat();
    closeButtonHovered = closeButtonBounds.contains(local);
    copyButtonHovered = copyButtonBounds.contains(local);
    pasteButtonHovered = pasteButtonBounds.contains(local);

    if (wasCloseHovered != closeButtonHovered ||
        wasCopyHovered != copyButtonHovered ||
        wasPasteHovered != pasteButtonHovered) {
        repaint();
    }
}

void MainComponent::EffectsPanel::mouseExit(const juce::MouseEvent&) {
    // Fires when the cursor leaves the panel or moves onto any child
    // (viewport, sliders, resetButton). In every case the header buttons
    // can no longer be hovered, so clear the flags or they stay stuck.
    if (closeButtonHovered || copyButtonHovered || pasteButtonHovered) {
        closeButtonHovered = false;
        copyButtonHovered = false;
        pasteButtonHovered = false;
        repaint();
    }
}
