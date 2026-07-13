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

// ==================== Copy/Paste System ====================

void MainComponent::onSelectClip(size_t trackIndex, int clipIndex) {
    // Selecting any clip leaves the inline envelope/fade editor (covers selecting a clip in a
    // different lane, which that lane's own mouse handler can't catch).
    commitAndClearEnvelopeEditors();
    if (isFadeEditing()) commitAndClearFadeEditors();

    // A normal (non-⌘) click on a clip or empty space drops any mass-selection.
    // Marquee and group-drag gestures return before reaching here, so they're unaffected.
    clearMultiSelection();

    // First select the track if different
    if (static_cast<int>(trackIndex) != selectedTrackIndex) {
        onTrackSelect(trackIndex);
    }

    // Set the selected clip index
    selectedClipIndex = clipIndex;

    // Reset duplicate chain when selecting a new clip
    nextDuplicatePosition = -1;

    // Update all waveform components to reflect selection state
    for (size_t i = 0; i < trackLanes.size(); i++) {
        if (auto* waveform = trackLanes[i]->getWaveformComponent()) {
            waveform->setSelectedClipIndex(i == trackIndex ? clipIndex : -1);
        }
    }
}

void MainComponent::onCopyClip() {
    // MULTI-SELECTION: copy the whole group, storing each clip's offset from the group
    // anchor (earliest start / topmost track) so paste preserves the relative layout.
    if (!selectedClipIds.empty()) {
        clipboardClips.clear();
        clipboardClip.reset();
        bool first = true;
        int minStart = 0; int minTrack = 0;
        struct Tmp { AudioClip clip; int track; int start; };
        std::vector<Tmp> tmp;
        for (size_t t = 0; t < tracks.size(); ++t) {
            for (const auto& c : tracks[t].clips) {
                if (selectedClipIds.count(c.clipId) == 0) continue;
                tmp.push_back({ c, (int)t, c.startPosition });
                if (first) { minStart = c.startPosition; minTrack = (int)t; first = false; }
                else { minStart = std::min(minStart, c.startPosition); minTrack = std::min(minTrack, (int)t); }
            }
        }
        for (auto& e : tmp) {
            AudioClip cc = e.clip;
            cc.deepCopyEffects();
            clipboardClips.push_back({ std::move(cc), e.start - minStart, e.track - minTrack });
        }
        statusLabel->setText("Copied " + juce::String((int)clipboardClips.size())
                             + (clipboardClips.size() == 1 ? " clip" : " clips"), juce::dontSendNotification);
        statusLabel->setColour(juce::Label::textColourId, getAccentColor());
        return;
    }

    // Single-clip path. Clear any stale group clipboard so paste uses the single clip.
    clipboardClips.clear();

    // Validate track selection
    if (selectedTrackIndex < 0 || selectedTrackIndex >= static_cast<int>(tracks.size())) {
        statusLabel->setText("No track selected", juce::dontSendNotification);
        statusLabel->setColour(juce::Label::textColourId, DAWColors::textDim);
        return;
    }

    // Validate clip selection
    if (selectedClipIndex < 0 || selectedClipIndex >= static_cast<int>(tracks[selectedTrackIndex].clips.size())) {
        statusLabel->setText("No clip selected", juce::dontSendNotification);
        statusLabel->setColour(juce::Label::textColourId, DAWColors::textDim);
        return;
    }

    // Deep copy the clip to clipboard
    clipboardClip = tracks[selectedTrackIndex].clips[selectedClipIndex];
    clipboardClip->deepCopyEffects();

    statusLabel->setText("Clip copied", juce::dontSendNotification);
    statusLabel->setColour(juce::Label::textColourId, getAccentColor());
}

void MainComponent::onCutClip() {
    // MULTI-SELECTION: copy the whole group, then remove every selected clip in one undo step.
    if (!selectedClipIds.empty()) {
        onCopyClip();                  // fills clipboardClips (copy is non-destructive, no undo)
        saveUndoState("Cut clips");

        std::set<size_t> affectedTracks;
        for (size_t t = 0; t < tracks.size(); ++t) {
            auto& clips = tracks[t].clips;
            for (int i = static_cast<int>(clips.size()) - 1; i >= 0; --i) {
                if (selectedClipIds.count(clips[i].clipId) == 0) continue;
                if (clips[i].clipId != 0 && instrumentProcessor)
                    instrumentProcessor->cancelJobsForClip(clips[i].clipId);
                clips.erase(clips.begin() + i);
                affectedTracks.insert(t);
            }
        }

        const int removed = static_cast<int>(selectedClipIds.size());
        clearMultiSelection();
        selectedClipIndex = -1;
        for (size_t t : affectedTracks) refreshTrackOverlay(t);

        if (playing || recording) {
            refreshPlayerTracksAfterEdit(affectedTracks);
        } else {
            player.clearTracks();
            for (const auto& track : tracks) {
                auto rendered = track.renderToBuffer();
                if (!rendered.empty()) player.addTrack(rendered);
            }
        }
        updateTrackContainerSize();
        for (auto& lane : trackLanes)
            if (lane) { if (auto* w = lane->getWaveformComponent()) w->repaint(); lane->repaint(); }
        repaint();

        statusLabel->setText("Cut " + juce::String(removed) + (removed == 1 ? " clip" : " clips"),
                             juce::dontSendNotification);
        statusLabel->setColour(juce::Label::textColourId, getAccentColor());
        return;
    }

    // SINGLE CLIP: validate, copy, then delete (onDeleteClip handles its own undo).
    if (selectedTrackIndex < 0 || selectedTrackIndex >= static_cast<int>(tracks.size())
        || selectedClipIndex < 0 || selectedClipIndex >= static_cast<int>(tracks[selectedTrackIndex].clips.size())) {
        statusLabel->setText("No clip selected", juce::dontSendNotification);
        statusLabel->setColour(juce::Label::textColourId, DAWColors::textDim);
        return;
    }
    onCopyClip();
    onDeleteClip(static_cast<size_t>(selectedTrackIndex), selectedClipIndex);
    statusLabel->setText("Cut clip", juce::dontSendNotification);
    statusLabel->setColour(juce::Label::textColourId, getAccentColor());
}
