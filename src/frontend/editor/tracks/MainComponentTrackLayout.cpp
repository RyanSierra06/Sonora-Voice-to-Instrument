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
void MainComponent::scrollToRevealClip(size_t trackIdx, int samplePosition) {
    if (trackIdx >= tracks.size()) return;
    const float PIXELS_PER_SAMPLE = 120.0f / 44100.0f;
    const int clipX = static_cast<int>(samplePosition * PIXELS_PER_SAMPLE);
    const int trackY = static_cast<int>(trackIdx) * (TRACK_HEIGHT + 1);

    const int viewW = trackViewport.getWidth();
    const int viewH = trackViewport.getHeight();
    int viewX = trackViewport.getViewPositionX();
    int viewY = trackViewport.getViewPositionY();

    const int margin = 80;
    if (clipX < viewX + margin)            viewX = std::max(0, clipX - margin);
    else if (clipX > viewX + viewW - margin) viewX = clipX - viewW + margin;

    if (trackY < viewY)                                  viewY = trackY;
    else if (trackY + TRACK_HEIGHT > viewY + viewH)      viewY = trackY + TRACK_HEIGHT - viewH;

    const int maxX = std::max(0, trackContainer.getWidth() - viewW);
    const int maxY = std::max(0, trackContainer.getHeight() - viewH);
    viewX = std::clamp(viewX, 0, maxX);
    viewY = std::clamp(viewY, 0, maxY);

    trackViewport.setViewPosition(viewX, viewY);
    controlsViewport.setViewPosition(0, viewY);
}

void MainComponent::scrollToRevealTrack(size_t trackIdx) {
    if (trackIdx >= tracks.size()) return;
    const int trackY = static_cast<int>(trackIdx) * (TRACK_HEIGHT + 1);
    const int viewH = trackViewport.getHeight();
    int viewY = trackViewport.getViewPositionY();
    if (trackY < viewY)                             viewY = trackY;
    else if (trackY + TRACK_HEIGHT > viewY + viewH) viewY = trackY + TRACK_HEIGHT - viewH;
    const int maxY = std::max(0, trackContainer.getHeight() - viewH);
    viewY = std::clamp(viewY, 0, maxY);
    trackViewport.setViewPosition(trackViewport.getViewPositionX(), viewY);
    controlsViewport.setViewPosition(0, viewY);
}

void MainComponent::updateTrackLanes() {
    // Rebuild only when track count changes
    const bool needsRebuild = (trackLanes.size() != tracks.size());
    if (needsRebuild) {
        // Clear both containers
        trackControlPanels.clear();
        trackLanes.clear();
        // Detach old overlays from MainComponent before clearing.
        for (auto& ov : trackOverlays) {
            if (ov) removeChildComponent(ov.get());
        }
        trackOverlays.clear();
        controlsContainer.removeAllChildren();
        trackContainer.removeAllChildren();

        trackControlPanels.reserve(tracks.size());
        trackLanes.reserve(tracks.size());
        trackOverlays.reserve(tracks.size());
        
        for (size_t i = 0; i < tracks.size(); i++) {
            // Create control panel (fixed left side)
            auto panel = std::make_unique<TrackControlPanel>(
                i, tracks[i],
                [this](size_t idx) { this->onTrackSelect(idx); },
                [this](size_t idx) { this->onDeleteClipAtPlayhead(idx); },
                [this](size_t idx, float vol) { this->onTrackVolumeChange(idx, vol); },
                [this](size_t idx, bool muted) { this->onTrackMuteChange(idx, muted); },
                [this](size_t idx) { this->onSplitAtPlayhead(idx); },
                [this](size_t idx, const std::string& inst) { this->onInstrumentChange(idx, inst); },
                [this]() {
                    if (shortcutsPanel && shortcutsPanel->isVisible()) {
                        shortcutsPanel->hide();
                    }
                }
            );
            panel->setInstrument(tracks[i].instrumentName);
            panel->onInstrumentPopupRequested = [this](size_t idx) {
                if (instrumentPicker) instrumentPicker->showForTrack(idx);
            };
            // Snapshot before a mute/solo toggle so the change is undoable.
            panel->onBeforeMuteSoloEdit = [this]() { saveUndoState("Toggle mute/solo"); };
            trackControlPanels.push_back(std::move(panel));
            controlsContainer.addAndMakeVisible(trackControlPanels.back().get());
            
            // Create waveform lane (scrollable right side)
            auto lane = std::make_unique<TrackLaneComponent>(i, tracks[i]);
            
            // Set up track selection callback - clicking on waveform area selects track
            size_t trackIdx = i;
            lane->onSelectCallback = [this, trackIdx](size_t idx) {
                this->onTrackSelect(idx);
            };
            
            // Set up clip deletion callback
            if (auto* waveform = lane->getWaveformComponent()) {
                waveform->onDeleteClip = [this, trackIdx](int clipIndex) {
                    this->onDeleteClip(trackIdx, clipIndex);
                };
                
                // Set up clip drag callback
                waveform->onClipDrag = [this, trackIdx](int clipIndex, int newPosition, bool isDragging) {
                    this->onClipDrag(trackIdx, clipIndex, newPosition, isDragging);
                };
                
                // Set up clip resize callback
                waveform->onClipResize = [this, trackIdx](int clipIndex, int newStartPosition, int newLength, bool isResizing, bool isRightEdge) {
                    this->onClipResize(trackIdx, clipIndex, newStartPosition, newLength, isResizing, isRightEdge);
                };
                
                // Set up callback to check if clip is being cross-track dragged (to hide it on source track)
                waveform->isClipCrossTrackDragged = [this, trackIdx](int clipIndex) -> bool {
                    // Check if this clip is being cross-track dragged
                    if (this->isDraggingClip &&
                        this->draggingSourceTrackIndex == trackIdx &&
                        this->draggingClipIndex == clipIndex &&
                        this->isCrossTrackDrag) {
                        return true; // Hide it - it's being shown on target track
                    }
                    return false;
                };

                // Set up clip selection callback
                waveform->onSelectClip = [this, trackIdx](int clipIndex) {
                    this->onSelectClip(trackIdx, clipIndex);
                };

                // Set up clip context menu callback (right-click)
                waveform->onClipContextMenu = [this, trackIdx](int clipIndex, juce::Point<int> screenPos) {
                    this->showClipContextMenu(trackIdx, clipIndex, screenPos);
                };

                // Set up callback to check if clip has effects
                waveform->onGetClipEffectsCount = [this, trackIdx](int clipIndex) -> int {
                    if (trackIdx < mixerTracks.size()) {
                        return mixerTracks[trackIdx].getEffectCount();
                    }
                    return 0;
                };

                waveform->onEnvelopeChange = [this, trackIdx](int clipIndex, int pointIndex, int sampleOffset, float gain, int action, bool isDragging) {
                    this->onEnvelopeChange(trackIdx, clipIndex, pointIndex, sampleOffset, gain, action, isDragging);
                };

                waveform->onNoteEdited = [this, trackIdx](int clipIndex, int noteIndex, int newPitch, bool isDragging) {
                    this->onNoteEdited(trackIdx, clipIndex, noteIndex, newPitch, isDragging);
                };
                waveform->onNotePreview = [this, trackIdx](int clipIndex, int noteIndex, int pitch, bool gestureStart) {
                    this->previewNotePitch(trackIdx, clipIndex, noteIndex, pitch, gestureStart);
                };
                waveform->setNoteAnalyzingFlag(&noteEditAnalyzing);
                waveform->setNoteSpinnerAngle(&noteSpinnerAngle);

                waveform->onFadeChange = [this, trackIdx](int clipIndex, int handle, int newLen, int action, bool isDragging, int newTopGainMilli) {
                    this->onFadeChange(trackIdx, clipIndex, handle, newLen, action, isDragging, newTopGainMilli);
                };

                // Keep the on-top fade-dot layer in sync with the waveform (hover/drag/grab).
                waveform->onFadeVisualChanged = [this] { if (fadeDotOverlay) fadeDotOverlay->repaint(); };

                // Keep the on-top envelope-dot layer in sync with the waveform (hover/drag/select).
                waveform->onEnvelopeVisualChanged = [this] { if (envelopeDotOverlay) envelopeDotOverlay->repaint(); };

                // Point the waveform at the shared multi-selection set for group highlight
                waveform->setSelectedClipIds(&selectedClipIds);
                waveform->setGroupDragActiveFlag(&groupDragActive);
            }
            
            trackLanes.push_back(std::move(lane));
            trackContainer.addAndMakeVisible(trackLanes.back().get());

            // Per-track conversion overlay. Lives as a child of MainComponent
            // (not inside the viewport) so it stays anchored on screen as the
            // user scrolls horizontally. Hidden until refreshTrackOverlay()
            // activates it.
            auto overlay = std::make_unique<TrackConversionOverlay>();
            overlay->setAccentColor(customAccentColor);
            overlay->setVisible(false);
            addChildComponent(overlay.get());
            trackOverlays.push_back(std::move(overlay));
        }

        // Apply current accent color to all newly created panels and waveforms
        for (auto& panel : trackControlPanels) {
            if (panel) {
                panel->updateAccentColor(customAccentColor);
            }
        }
        for (auto& lane : trackLanes) {
            if (lane) {
                if (auto* waveform = lane->getWaveformComponent()) {
                    waveform->updateAccentColor(customAccentColor);
                }
            }
        }
    }

    // Preserve scroll position before updating container size
    // This is important to prevent viewport jumps when track lanes are updated
    const int preservedScrollX = trackViewport.getViewPositionX();
    const int preservedScrollY = trackViewport.getViewPositionY();
    
    updateTrackContainerSize();

    // Get the actual container width after update (in case it changed)
    int waveformWidth = trackContainer.getWidth();
    float trackY = 0.0f;
    
    for (size_t i = 0; i < tracks.size(); i++) {
        // Position control panels
        if (i < trackControlPanels.size()) {
            trackControlPanels[i]->setBounds(0, static_cast<int>(trackY), TRACK_CONTROLS_WIDTH, TRACK_HEIGHT);
            trackControlPanels[i]->setSelected(static_cast<int>(i) == selectedTrackIndex);
            trackControlPanels[i]->setInstrument(tracks[i].instrumentName);
        }

        // Position waveform lanes
        if (i < trackLanes.size()) {
            trackLanes[i]->setBounds(0, static_cast<int>(trackY), waveformWidth, TRACK_HEIGHT);
            trackLanes[i]->setSelected(static_cast<int>(i) == selectedTrackIndex);
            if (auto* wf = trackLanes[i]->getWaveformComponent()) {
                wf->setInstrumentName(tracks[i].instrumentName);
            }
        }

        trackY += TRACK_HEIGHT + 1;
    }
    
    // Restore scroll position after all updates to prevent viewport jumps
    // Only restore if the preserved position is still valid
    // Use the actual container width to calculate max scroll
    int viewportWidth = trackViewport.getWidth();
    int maxScrollX = std::max(0, waveformWidth - viewportWidth);
    int finalScrollX = std::min(preservedScrollX, maxScrollX);
    // Only restore if position actually changed to avoid interfering with drag operations
    int currentScrollX = trackViewport.getViewPositionX();
    if (currentScrollX != finalScrollX) {
        trackViewport.setViewPosition(finalScrollX, preservedScrollY);
    }

    // Update container sizes
    int totalHeight = static_cast<int>(trackY);
    controlsContainer.setSize(TRACK_CONTROLS_WIDTH, totalHeight);
    controlsContainer.setBounds(0, 0, TRACK_CONTROLS_WIDTH, totalHeight);
    trackContainer.setSize(waveformWidth, totalHeight);
    trackContainer.setBounds(0, 0, waveformWidth, totalHeight);

    // Keep conversion overlays positioned in lockstep with the new track layout.
    updateTrackOverlayBounds();

    // Make sure every lane's beat grid reflects the current tempo (covers new tracks
    // and project loads, where bpm is restored before the lanes are built).
    pushGridTempoToLanes();
}

int MainComponent::getMaxWaveformWidth() const {
    int maxWidth = 1000; // Minimum width
    const float PIXELS_PER_SAMPLE = 120.0f / 44100.0f;
    
    for (const auto& track : tracks) {
        int trackLength = track.getTotalLength();
        if (trackLength > 0) {
            int width = static_cast<int>(trackLength * PIXELS_PER_SAMPLE);
            if (width > maxWidth) maxWidth = width;
        }
    }
    
    // Include current recording clip
    if (recording && recordingTrackIndex >= 0) {
        int recordingEnd = currentRecordingClip.getEndPosition();
        int width = static_cast<int>(recordingEnd * PIXELS_PER_SAMPLE);
        if (width > maxWidth) maxWidth = width;
    }
    return maxWidth;
}

void MainComponent::updateTrackContainerSize() {
    // Keep current vertical scroll; preserve horizontal scroll as much as possible
    const int viewX = trackViewport.getViewPositionX();
    const int viewY = trackViewport.getViewPositionY();

    const int maxWaveformWidth = getMaxWaveformWidth();
    // trackContainer is the waveform area only (not including TRACK_CONTROLS_WIDTH)
    // Add padding for scrollable area
    int waveformContainerWidth = maxWaveformWidth + 48;
    // Ensure minimum width matches viewport width (minus controls) to allow full scrolling
    int minWidth = getWidth() - TRACK_CONTROLS_WIDTH;
    if (waveformContainerWidth < minWidth) waveformContainerWidth = minWidth;
    
    // IMPORTANT: Ensure container is always wide enough to allow clicking/dragging anywhere
    // The container should be at least as wide as the viewport plus some extra space
    // This prevents artificial limits when scrolling and clicking
    int viewportWidth = trackViewport.getWidth();
    if (waveformContainerWidth < viewportWidth + 1000) {
        // Add extra space to allow clicking beyond current content
        waveformContainerWidth = viewportWidth + 1000;
    }
    
    // CRITICAL: During drag operations, preserve the maximum width reached
    // This prevents the container from shrinking when clips are dragged left after extending right
    // The container should only grow, never shrink during drag operations
    if (isDraggingClip) {
        // Track the maximum width reached during this drag operation
        int currentContainerWidth = trackContainer.getWidth();
        if (currentContainerWidth > maxContainerWidthReached) {
            maxContainerWidthReached = currentContainerWidth;
        }
        
        // Use the maximum of calculated width and the maximum width reached
        // This ensures the container never shrinks during drag operations
        waveformContainerWidth = std::max(waveformContainerWidth, maxContainerWidthReached);
    } else {
        // Not dragging - reset the maximum width tracker for next drag operation
        // But preserve current width if it's larger than calculated
        int currentContainerWidth = trackContainer.getWidth();
        waveformContainerWidth = std::max(waveformContainerWidth, currentContainerWidth);
        maxContainerWidthReached = 0; // Reset for next drag operation
    }

    // Honor any extra timeline width the user requested by dragging the bottom
    // horizontal scrollbar to the far right (see timerCallback). Sticky like the
    // clip-drag extension above: the container only grows, never shrinks.
    waveformContainerWidth = std::max(waveformContainerWidth, requestedTimelineWidth);

    // Update container and all track lane widths
    if (trackContainer.getWidth() != waveformContainerWidth) {
        trackContainer.setSize(waveformContainerWidth, trackContainer.getHeight());
        trackContainer.setBounds(0, 0, waveformContainerWidth, trackContainer.getHeight());
        
        // Update all track lane widths to match container
        for (size_t i = 0; i < trackLanes.size(); i++) {
            // Safety check
            if (i >= trackLanes.size() || !trackLanes[i]) {
                continue;
            }
            try {
                auto currentBounds = trackLanes[i]->getBounds();
                trackLanes[i]->setBounds(0, currentBounds.getY(), waveformContainerWidth, currentBounds.getHeight());
            } catch (...) {
                // If setting bounds fails, just continue
            }
        }
        
        // Preserve scroll position - clamp to valid range
        int maxScrollX = std::max(0, waveformContainerWidth - trackViewport.getWidth());
        int clampedViewX = std::min(viewX, maxScrollX);
        trackViewport.setViewPosition(clampedViewX, viewY);
    }
    // NOTE: If container size didn't change, don't modify scroll position at all
    // This prevents interfering with drag operations or other scroll-dependent operations
}
