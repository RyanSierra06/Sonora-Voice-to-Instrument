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

void MainComponent::mouseDown(const juce::MouseEvent& e) {
    // Bottom horizontal scrollbar: begin tracking a possible drag-to-extend.
    {
        auto& hbar = trackViewport.getHorizontalScrollBar();
        if (e.eventComponent == &hbar) {
            isDraggingHScrollbar = true;
            hScrollLastMouseX = e.getEventRelativeTo(&hbar).x;
            return;
        }
    }

    // If shortcuts panel is visible and we click outside it, close it
    if (shortcutsPanel && shortcutsPanel->isVisible()) {
        auto panelBounds = shortcutsPanel->getBounds();
        if (!panelBounds.contains(e.getPosition())) {
            shortcutsPanel->hide();
        }
    }
    
    // If settings panel is visible and we click outside it, close it
    if (settingsPanel && settingsPanel->isVisible()) {
        auto panelBounds = settingsPanel->getBounds();
        if (!panelBounds.contains(e.getPosition())) {
            settingsPanel->hide();
        }
    }

    // Playhead clicks are handled by PlayheadOverlay
}

void MainComponent::mouseDrag(const juce::MouseEvent& e) {
    // Bottom horizontal scrollbar: keep tracking the drag position so timerCallback
    // can detect "held at the far right" and expand the timeline.
    {
        auto& hbar = trackViewport.getHorizontalScrollBar();
        if (e.eventComponent == &hbar) {
            isDraggingHScrollbar = true;
            hScrollLastMouseX = e.getEventRelativeTo(&hbar).x;
            return;
        }
    }

    try {
        // Handle cross-track clip dragging
        // Check if any waveform is currently dragging a clip
        bool anyWaveformDragging = false;
        
        // Safety check: ensure trackLanes is valid
        if (trackLanes.empty()) {
            return;
        }
        
        for (size_t i = 0; i < trackLanes.size(); i++) {
            // Safety check
            if (i >= trackLanes.size() || !trackLanes[i]) {
                continue;
            }
            
            if (auto* waveform = trackLanes[i]->getWaveformComponent()) {
                if (waveform->isDraggingClip()) {
                    anyWaveformDragging = true;
                    isDraggingClip = true;
                    draggingSourceTrackIndex = i;
                    draggingClipIndex = waveform->getDraggingClipIndex();
                    draggingNewPosition = waveform->getDragPosition();
                    
                    // Check which track the mouse is currently over (using global position)
                    try {
                        juce::Point<int> globalMousePos = juce::Desktop::getInstance().getMousePosition();
                        juce::Point<int> localMousePos = trackViewport.getLocalPoint(nullptr, globalMousePos);
                        juce::Point<int> containerMousePos = trackContainer.getLocalPoint(&trackViewport, localMousePos);
                        
                        // Find which track lane contains the mouse
                        for (size_t j = 0; j < trackLanes.size(); j++) {
                            // Safety check
                            if (j >= trackLanes.size() || !trackLanes[j]) {
                                continue;
                            }
                            
                            if (trackLanes[j]->getBounds().contains(containerMousePos)) {
                                draggingTargetTrackIndex = j;
                                
                                // Calculate position in target track
                                juce::Point<int> lanePos = trackLanes[j]->getLocalPoint(&trackContainer, containerMousePos);
                                const float PIXELS_PER_SAMPLE = 120.0f / 44100.0f;
                                int scrollX = trackViewport.getViewPositionX();
                                if (scrollX < 0) scrollX = 0;
                                int adjustedX = lanePos.x + scrollX;
                                draggingNewPosition = std::max(0, static_cast<int>(adjustedX / PIXELS_PER_SAMPLE));
                                break;
                            }
                        }
                    } catch (...) {
                        // If coordinate conversion fails, just use current drag state
                    }
                    
                    // Repaint to show drag preview
                    repaint();
                    for (size_t k = 0; k < trackLanes.size(); k++) {
                        if (k < trackLanes.size() && trackLanes[k]) {
                            trackLanes[k]->repaint();
                        }
                    }
                    break;
                }
            }
        }
        
        if (!anyWaveformDragging && isDraggingClip) {
            // Drag ended but we still have state - clear it
            isDraggingClip = false;
            maxContainerWidthReached = 0; // Reset maximum width tracker
        }
        
        // Playhead dragging is handled by PlayheadOverlay (if not dragging clip)
        if (!anyWaveformDragging) {
            // Playhead dragging handled elsewhere
        }
    } catch (...) {
        // If anything fails, just do nothing
    }
}

void MainComponent::mouseUp(const juce::MouseEvent& e) {
    // Bottom horizontal scrollbar: end the drag-to-extend gesture.
    {
        auto& hbar = trackViewport.getHorizontalScrollBar();
        if (e.eventComponent == &hbar) {
            isDraggingHScrollbar = false;
            return;
        }
    }

    // Note: Clip drag completion is handled in onClipDrag when isDragging=false
    // This mouseUp is only a fallback in case the callback wasn't called
    // But we check if isDraggingClip is still true to avoid double-move
    if (isDraggingClip) {
        // The move should have been handled by onClipDrag callback
        // But if for some reason it wasn't, we'll handle it here as fallback
        // However, we need to be very careful to avoid double-move
        
        // Just reset state - the actual move was handled in onClipDrag
        // This is a safety fallback that only clears state
        isDraggingClip = false;
        draggingSourceTrackIndex = 0;
        draggingClipIndex = -1;
        draggingTargetTrackIndex = 0;
        maxContainerWidthReached = 0; // Reset maximum width tracker
        draggingNewPosition = 0;
        
        // Clear previews
        for (size_t i = 0; i < trackLanes.size(); i++) {
            if (i < trackLanes.size() && trackLanes[i]) {
                trackLanes[i]->clearDragPreview();
            }
        }
        
        repaint();
        for (size_t i = 0; i < trackLanes.size(); i++) {
            if (i < trackLanes.size() && trackLanes[i]) {
                trackLanes[i]->repaint();
            }
        }
    } else {
        // Handled by PlayheadOverlay
    }
}

void MainComponent::scrollBarMoved(juce::ScrollBar* scrollBar, double newRangeStart) {
    // During recording, prevent manual horizontal scrolling - force follow mode
    if (recording && scrollBar == &trackViewport.getHorizontalScrollBar()) {
        // Don't allow user to scroll during recording - it will auto-follow
        return;
    }
    
    // Sync vertical scroll between controls and waveform viewports
    if (scrollBar == &trackViewport.getVerticalScrollBar()) {
        controlsViewport.setViewPosition(0, trackViewport.getViewPositionY());
    }
    
    // Also sync if controls viewport scrolled (in case user scrolls there)
    if (scrollBar == &controlsViewport.getVerticalScrollBar()) {
        trackViewport.setViewPosition(trackViewport.getViewPositionX(), controlsViewport.getViewPositionY());
    }
    
    // Repaint to update the timeline and playhead when scrolling
    repaint();
    if (playheadOverlay) playheadOverlay->repaint();

    // Conversion overlays are anchored to MainComponent (not inside the viewport),
    // so we have to re-position them whenever the user scrolls vertically.
    updateTrackOverlayBounds();

    // The shift strips are anchored to the edited clip's on-screen corner (also outside the
    // viewport), so re-anchor them to the clip's new position when the user scrolls.
    if (isNoteEditing() && noteShiftToolbar && noteShiftToolbar->isShown()
        && noteEditTrack >= 0 && noteEditClipIdx >= 0)
        showNoteShiftToolbars(static_cast<size_t>(noteEditTrack), noteEditClipIdx);
    // The envelope/fade "Clear" chip is anchored the same way, so re-anchor it on scroll too.
    if (clipResetBar && clipResetBar->isShown())
        refreshClipEditResetBar();
}
