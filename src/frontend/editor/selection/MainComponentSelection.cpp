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

// ==================== Mass-select (group) helpers ====================

bool MainComponent::findClipById(uint64_t clipId, size_t& trackOut, int& indexOut) const {
    for (size_t t = 0; t < tracks.size(); ++t) {
        for (size_t i = 0; i < tracks[t].clips.size(); ++i) {
            if (tracks[t].clips[i].clipId == clipId) {
                trackOut = t;
                indexOut = static_cast<int>(i);
                return true;
            }
        }
    }
    return false;
}

void MainComponent::clearMultiSelection() {
    if (selectedClipIds.empty()) return;
    selectedClipIds.clear();
    for (auto& lane : trackLanes)
        if (lane) if (auto* w = lane->getWaveformComponent()) w->repaint();
}

// Recompute selectedClipIds from the current marquee rectangle. Coordinates are
// stored as: x = sample-pixels (container x minus the 4px lane inset), y = content
// pixels measured from the top of the track area (track t spans the band
// [t*(TRACK_HEIGHT+1), +TRACK_HEIGHT]). A clip is selected when the marquee touches it.
void MainComponent::updateMarqueeSelection() {
    const float PIXELS_PER_SAMPLE = 120.0f / 44100.0f;
    int x0 = std::min(marqueeStart.x, marqueeCurrent.x);
    int x1 = std::max(marqueeStart.x, marqueeCurrent.x);
    int y0 = std::min(marqueeStart.y, marqueeCurrent.y);
    int y1 = std::max(marqueeStart.y, marqueeCurrent.y);

    int sampleStart = std::max(0, static_cast<int>(x0 / PIXELS_PER_SAMPLE));
    int sampleEnd   = std::max(0, static_cast<int>(x1 / PIXELS_PER_SAMPLE));

    selectedClipIds.clear();
    const int stride = TRACK_HEIGHT + 1;
    for (size_t t = 0; t < tracks.size(); ++t) {
        int laneTop = static_cast<int>(t) * stride;
        int laneBottom = laneTop + TRACK_HEIGHT;
        if (laneBottom < y0 || laneTop > y1) continue; // lane outside marquee vertical band
        for (const auto& clip : tracks[t].clips) {
            if (clip.data.empty()) continue;
            int cs = clip.startPosition;
            int ce = clip.startPosition + clip.getRenderLength();
            bool overlaps = !(ce <= sampleStart || cs >= sampleEnd);
            if (overlaps) selectedClipIds.insert(clip.clipId);
        }
    }

    for (auto& lane : trackLanes)
        if (lane) if (auto* w = lane->getWaveformComponent()) w->repaint();
}

// Cursor-proximity auto-scroll shared by the marquee and group drag (mirrors the
// inline iMovie-style scroll used by single-clip dragging in onClipDrag).
void MainComponent::autoScrollForDrag() {
    int viewportWidth = trackViewport.getWidth();
    int currentScrollX = trackViewport.getViewPositionX();

    juce::Point<int> globalMousePos = juce::Desktop::getInstance().getMousePosition();
    juce::Point<int> viewportMousePos = trackViewport.getLocalPoint(nullptr, globalMousePos);
    int mouseXInViewport = viewportMousePos.x;

    if (smoothedScrollX == 0.0f) smoothedScrollX = static_cast<float>(currentScrollX);

    const int scrollTriggerMargin = 350;
    const int minScrollSpeed = 10;
    const int maxScrollSpeed = 110;
    bool needsScroll = false;
    int targetScrollX = currentScrollX;

    if (mouseXInViewport > viewportWidth - scrollTriggerMargin) {
        needsScroll = true;
        float p = static_cast<float>(mouseXInViewport - (viewportWidth - scrollTriggerMargin)) / scrollTriggerMargin;
        p = std::min(1.0f, std::max(0.0f, p));
        targetScrollX = currentScrollX + minScrollSpeed + static_cast<int>((maxScrollSpeed - minScrollSpeed) * p);
    }
    int leftTriggerMargin = scrollTriggerMargin + 100;
    if (mouseXInViewport < leftTriggerMargin) {
        needsScroll = true;
        float p;
        if (mouseXInViewport <= 0) p = 1.0f;
        else { p = static_cast<float>(leftTriggerMargin - mouseXInViewport) / leftTriggerMargin; p = std::min(1.0f, std::max(0.0f, p)); }
        targetScrollX = currentScrollX - (minScrollSpeed + static_cast<int>((maxScrollSpeed - minScrollSpeed) * p));
        targetScrollX = std::max(0, targetScrollX);
    }

    static int frameCounter = 0;
    frameCounter++;
    if (needsScroll && (frameCounter % 3 == 0)) {
        updateTrackContainerSize();
        int maxScrollX = std::max(0, trackContainer.getWidth() - viewportWidth);
        targetScrollX = std::min(targetScrollX, maxScrollX);
    }

    if (needsScroll) {
        const float SCROLL_SMOOTHING = 0.12f;
        smoothedScrollX += (static_cast<float>(targetScrollX) - smoothedScrollX) * SCROLL_SMOOTHING;
        int maxScrollX = std::max(0, trackContainer.getWidth() - viewportWidth);
        smoothedScrollX = std::max(0.0f, std::min(static_cast<float>(maxScrollX), smoothedScrollX));
        trackViewport.setViewPosition(static_cast<int>(std::round(smoothedScrollX)), trackViewport.getViewPositionY());
    } else {
        smoothedScrollX = static_cast<float>(currentScrollX);
    }
}

// Drop a whole multi-selection at once. timeDelta (samples) and trackDelta (tracks)
// are the anchor's movement; they're clamped at the GROUP level so the selection moves
// rigidly like one large clip. Each member carves out only NON-group clips (protectedIds),
// reusing the exact same overlap/split logic used for a single clip.
void MainComponent::onMoveClipGroup(int timeDelta, int trackDelta) {
    if (groupDragMembers.empty()) return;

    int minOrigStart = groupDragMembers.front().origStart;
    size_t minSrcTrack = groupDragMembers.front().srcTrack;
    size_t maxSrcTrack = groupDragMembers.front().srcTrack;
    for (auto& m : groupDragMembers) {
        minOrigStart = std::min(minOrigStart, m.origStart);
        minSrcTrack  = std::min(minSrcTrack, m.srcTrack);
        maxSrcTrack  = std::max(maxSrcTrack, m.srcTrack);
    }
    int maxTrackIdx = static_cast<int>(tracks.size()) - 1;
    if (maxTrackIdx < 0) return;

    // Clamp so the group never partially falls off the timeline edges.
    if (timeDelta < -minOrigStart) timeDelta = -minOrigStart;
    if (trackDelta < -static_cast<int>(minSrcTrack)) trackDelta = -static_cast<int>(minSrcTrack);
    if (trackDelta > maxTrackIdx - static_cast<int>(maxSrcTrack)) trackDelta = maxTrackIdx - static_cast<int>(maxSrcTrack);

    if (timeDelta == 0 && trackDelta == 0) return;

    saveUndoState("Move clips");

    std::set<uint64_t> groupIds;
    for (auto& m : groupDragMembers) groupIds.insert(m.clipId);

    // Pull every member out of its current track first (so members never collide
    // with each other), then place them all, carving only non-group clips.
    struct Pending { AudioClip clip; size_t targetTrack; };
    std::vector<Pending> pending;
    std::set<size_t> affectedTracks;
    for (auto& m : groupDragMembers) {
        size_t curTrack; int curIdx;
        if (!findClipById(m.clipId, curTrack, curIdx)) continue;
        AudioClip copy = tracks[curTrack].clips[curIdx];
        tracks[curTrack].clips.erase(tracks[curTrack].clips.begin() + curIdx);
        affectedTracks.insert(curTrack);

        size_t tgt = static_cast<size_t>(std::clamp(static_cast<int>(m.srcTrack) + trackDelta, 0, maxTrackIdx));
        copy.startPosition = std::max(0, m.origStart + timeDelta);
        if (instrumentProcessor) instrumentProcessor->cancelJobsForClip(copy.clipId);
        pending.push_back({ std::move(copy), tgt });
    }

    for (auto& p : pending) {
        handleClipCollisions(p.targetTrack, p.clip, &groupIds);
        tracks[p.targetTrack].clips.push_back(p.clip);
        affectedTracks.insert(p.targetTrack);
    }

    for (size_t t : affectedTracks) {
        std::sort(tracks[t].clips.begin(), tracks[t].clips.end(),
                  [](const AudioClip& a, const AudioClip& b) { return a.startPosition < b.startPosition; });
    }

    // Reconcile each moved clip with its (possibly new) track instrument, by stable id
    // (same four-case logic as onMoveClip, so cross-instrument moves convert/cache correctly).
    for (uint64_t id : groupIds) {
        size_t t; int idx;
        if (!findClipById(id, t, idx)) continue;
        auto& movedClip = tracks[t].clips[idx];
        const std::string& targetInstrument = tracks[t].instrumentName;
        const int grpEffKeyRoot = (movedClip.clipKeyRoot == -2)
            ? projectKeyRoot : movedClip.clipKeyRoot;
        if (targetInstrument == "Voice" && grpEffKeyRoot >= 0) {
            // Voice track + a key = autotune (and re-apply note edits) — see onMoveClip.
            movedClip.resourceDataKeepingTrim(movedClip.originalData);
            movedClip.instrumentProcessingState = AudioClip::InstrumentProcessingState::None;
            processClipForInstrument(t, idx);
        } else if (targetInstrument == "Voice" && movedClip.hasNoteOverrides()) {
            // Voice track, no key, but note edits/octave shift — render them as autotuned
            // voice so they're heard (see onMoveClip).
            movedClip.resourceDataKeepingTrim(movedClip.originalData);
            movedClip.instrumentProcessingState = AudioClip::InstrumentProcessingState::None;
            queueNoteEditRender(t, idx);
        } else if (targetInstrument == "Voice") {
            movedClip.resourceDataKeepingTrim(movedClip.originalData);
            movedClip.instrumentProcessingState = AudioClip::InstrumentProcessingState::None;
        } else if (clipNeedsConversion(t, movedClip)) {
            movedClip.resourceDataKeepingTrim(movedClip.originalData);
            movedClip.instrumentProcessingState = AudioClip::InstrumentProcessingState::None;
            processClipForInstrument(t, idx);
        } else {
            movedClip.resourceDataKeepingTrim(movedClip.instrumentData);
            movedClip.instrumentProcessingState = AudioClip::InstrumentProcessingState::Done;
        }
    }

    for (size_t t : affectedTracks) refreshTrackOverlay(t);

    // Keep the moved group selected.
    selectedClipIds = groupIds;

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
    for (auto& lane : trackLanes) {
        if (lane) {
            if (auto* w = lane->getWaveformComponent()) w->repaint();
            lane->repaint();
        }
    }
    repaint();

    if (statusLabel) {
        statusLabel->setText("Moved " + juce::String((int)groupIds.size()) + " clips", juce::dontSendNotification);
        statusLabel->setColour(juce::Label::textColourId, getAccentColor());
    }
}

void MainComponent::onTrackSelect(size_t trackIndex) {
    if (trackIndex < tracks.size()) {
        // Preserve scroll position before any updates
        const int preservedScrollX = trackViewport.getViewPositionX();
        const int preservedScrollY = trackViewport.getViewPositionY();

        // Only clear clip selection when actually CHANGING tracks
        bool trackChanged = (static_cast<int>(trackIndex) != selectedTrackIndex);
        selectedTrackIndex = static_cast<int>(trackIndex);

        if (trackChanged) {
            selectedClipIndex = -1;  // Clear clip selection when changing tracks

            // Clear clip selection visuals on all waveform components
            for (size_t i = 0; i < trackLanes.size(); i++) {
                if (auto* waveform = trackLanes[i]->getWaveformComponent()) {
                    waveform->setSelectedClipIndex(-1);
                }
            }
        }

        // Only update track lanes if track count changed (rebuild needed)
        // Otherwise, just update selection state without rebuilding
        const bool needsRebuild = (trackLanes.size() != tracks.size());
        if (needsRebuild) {
            updateTrackLanes();
        } else {
            // Just update selection state for existing track lanes
            for (size_t i = 0; i < trackLanes.size() && i < trackControlPanels.size(); i++) {
                if (i < trackControlPanels.size()) {
                    trackControlPanels[i]->setSelected(static_cast<int>(i) == selectedTrackIndex);
                }
                if (i < trackLanes.size()) {
                    trackLanes[i]->setSelected(static_cast<int>(i) == selectedTrackIndex);
                }
            }
        }
        
        // Restore scroll position after updates to prevent viewport jumps
        trackViewport.setViewPosition(preservedScrollX, preservedScrollY);
    }
}
