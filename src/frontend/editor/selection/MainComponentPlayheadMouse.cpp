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

void MainComponent::PlayheadOverlay::mouseDown(const juce::MouseEvent& e) {
    // If shortcuts panel is visible and we click outside it, close it
    // This needs to be checked here because PlayheadOverlay intercepts all clicks in track area
    if (owner.shortcutsPanel && owner.shortcutsPanel->isVisible()) {
        // Convert click position to MainComponent coordinates
        juce::Point<int> mainComponentPos = e.getEventRelativeTo(&owner).getPosition();
        auto panelBounds = owner.shortcutsPanel->getBounds();
        if (!panelBounds.contains(mainComponentPos)) {
            owner.shortcutsPanel->hide();
            return; // Don't process playhead update if closing panel
        }
    }
    
    // If settings panel is visible and we click outside it, close it
    if (owner.settingsPanel && owner.settingsPanel->isVisible()) {
        // Convert click position to MainComponent coordinates
        juce::Point<int> mainComponentPos = e.getEventRelativeTo(&owner).getPosition();
        auto panelBounds = owner.settingsPanel->getBounds();
        if (!panelBounds.contains(mainComponentPos)) {
            owner.settingsPanel->hide();
            return; // Don't process playhead update if closing panel
        }
    }

    if (owner.recording) return;

    // MODAL "edit volume": route the press straight to the edited clip's waveform (grab/add
    // a dot, right-click delete, or its own off-clip exit). A press anywhere else finishes
    // editing. Never scrub the playhead or drag clips while editing.
    if (owner.isEnvelopeEditing()) {
        // 2-finger / right click: never open a context menu mid-edit — just exit.
        if (e.mods.isRightButtonDown()) {
            owner.commitAndClearEnvelopeEditors();
            dragging = false;
            return;                          // suppress the menu, consume the click
        }
        // Left-click INSIDE the edited clip -> let the waveform edit (grab/add a dot).
        if (auto* wf = owner.envelopeEditWaveform()) {
            if (wf->isShowing()) {
                juce::MouseEvent we = e.getEventRelativeTo(wf);
                if (wf->getLocalBounds().contains(we.getPosition())) {
                    wf->mouseDown(we);
                    dragging = false;
                    return;                  // editing this clip; consume
                }
            }
        }
        // Left-click anywhere OFF the edited clip -> just leave the editor and CONSUME the
        // click. The user clicks a second time (now that the editor is closed) to actually
        // do anything — move the playhead, select another clip, start a marquee, etc.
        owner.commitAndClearEnvelopeEditors();
        dragging = false;
        return;
    }

    // MODAL "edit notes": route the press to the edited clip's waveform (grab a note,
    // or right-click for the context menu); a press anywhere else finishes editing.
    if (owner.isNoteEditing()) {
        // 2-finger / right click: never open a context menu mid-edit — just exit.
        if (e.mods.isRightButtonDown()) {
            owner.commitAndClearNoteEditors();
            dragging = false;
            return;                          // suppress the menu, consume the click
        }
        // Left-click INSIDE the edited clip -> let the waveform edit (grab a note).
        if (auto* wf = owner.noteEditWaveform()) {
            if (wf->isShowing()) {
                juce::MouseEvent we = e.getEventRelativeTo(wf);
                if (wf->getLocalBounds().contains(we.getPosition())) {
                    wf->mouseDown(we);
                    dragging = false;
                    return;                  // editing this clip; consume
                }
            }
        }
        // Left-click anywhere OFF the edited clip -> just leave the editor and CONSUME the
        // click. The user clicks a second time (now that the editor is closed) to actually
        // do anything — move the playhead, select another clip, start a marquee, etc.
        owner.commitAndClearNoteEditors();
        dragging = false;
        return;
    }

    // MODAL "edit fades": route the press to the edited clip's waveform (grab a corner
    // handle, or right-click for the context menu); a press anywhere else finishes editing.
    if (owner.isFadeEditing()) {
        // 2-finger / right click: never open a context menu mid-edit — just exit.
        if (e.mods.isRightButtonDown()) {
            owner.commitAndClearFadeEditors();
            dragging = false;
            return;                          // suppress the menu, consume the click
        }
        // Left-click INSIDE the edited clip -> let the waveform edit (grab a handle).
        if (auto* wf = owner.fadeEditWaveform()) {
            if (wf->isShowing()) {
                juce::MouseEvent we = e.getEventRelativeTo(wf);
                if (wf->getLocalBounds().contains(we.getPosition())) {
                    wf->mouseDown(we);
                    dragging = false;
                    return;                  // editing this clip; consume
                }
            }
        }
        // Left-click anywhere OFF the edited clip -> just leave the editor and CONSUME the
        // click. The user clicks a second time (now that the editor is closed) to actually
        // do anything — move the playhead, select another clip, start a marquee, etc.
        owner.commitAndClearFadeEditors();
        dragging = false;
        return;
    }

    const float PIXELS_PER_SAMPLE = 120.0f / 44100.0f;

    // Check if clicking on the timeline area (top 28 pixels)
    // If so, only handle playhead - don't forward to any tracks
    int clickY = e.y;
    const int TIMELINE_HEIGHT = 28;
    bool clickedOnTimeline = (clickY <= TIMELINE_HEIGHT);

    // ⌘+drag anywhere in the track area = marquee mass-select. This takes over the
    // gesture entirely (no clip move, no playhead scrub), satisfying "⌘+drag should
    // only mass-select, never move a clip". Right-click is left for the context menu.
    if (e.mods.isCommandDown() && !e.mods.isRightButtonDown() && !clickedOnTimeline) {
        beginMarquee(e);
        return;
    }

    const int TRACK_HEIGHT = 120;
    int clickedTrackIndex = -1;

    // Only check for track clicks if NOT clicking on the timeline
    if (!clickedOnTimeline) {
        // Adjust for timeline height
        int trackAreaY = clickY - TIMELINE_HEIGHT;

        // Safety check: ensure trackLanes and tracks are in sync
        if (owner.trackLanes.size() == owner.tracks.size() && !owner.trackLanes.empty()) {
            for (size_t i = 0; i < owner.trackLanes.size(); i++) {
                if (i >= owner.trackLanes.size() || !owner.trackLanes[i] || i >= owner.tracks.size()) {
                    continue;
                }

                int trackTop = static_cast<int>(i) * (TRACK_HEIGHT + 1) - owner.trackViewport.getViewPositionY();
                int trackBottom = trackTop + TRACK_HEIGHT;

                if (trackAreaY >= trackTop && trackAreaY < trackBottom) {
                    clickedTrackIndex = static_cast<int>(i);
                    break;
                }
            }
        }

        // GROUP DRAG: if the user presses on a clip that's part of a multi-selection,
        // arm a group move instead of forwarding to the per-track single-clip drag.
        // (Not forwarding means the selection is preserved and the waveform never starts
        // its own one-clip drag.) Whether it becomes a move or a plain click is decided
        // by the drag threshold in mouseDrag.
        if (clickedTrackIndex >= 0 && clickedTrackIndex < static_cast<int>(owner.trackLanes.size())
            && owner.selectedClipIds.size() > 1 && !e.mods.isRightButtonDown()) {
            if (auto* wf = owner.trackLanes[clickedTrackIndex]->getWaveformComponent()) {
                int wfX = e.getEventRelativeTo(wf).x;
                int clickedClip = wf->getClipIndexAtPosition(wfX);
                if (clickedClip >= 0 && clickedClip < static_cast<int>(owner.tracks[clickedTrackIndex].clips.size())
                    && owner.selectedClipIds.count(owner.tracks[clickedTrackIndex].clips[clickedClip].clipId) > 0) {
                    // Snapshot the group + group-level clamp inputs for the rigid move.
                    owner.groupDragMembers.clear();
                    groupMinOrigStart = 0; groupMinSrcTrack = 0; groupMaxSrcTrack = 0;
                    bool first = true;
                    for (size_t t = 0; t < owner.tracks.size(); ++t) {
                        for (const auto& c : owner.tracks[t].clips) {
                            if (owner.selectedClipIds.count(c.clipId) == 0) continue;
                            owner.groupDragMembers.push_back({ c.clipId, t, c.startPosition });
                            if (first) { groupMinOrigStart = c.startPosition; groupMinSrcTrack = (int)t; groupMaxSrcTrack = (int)t; first = false; }
                            else {
                                groupMinOrigStart = std::min(groupMinOrigStart, c.startPosition);
                                groupMinSrcTrack  = std::min(groupMinSrcTrack, (int)t);
                                groupMaxSrcTrack  = std::max(groupMaxSrcTrack, (int)t);
                            }
                        }
                    }
                    int sx = owner.trackViewport.getViewPositionX();
                    int sy = owner.trackViewport.getViewPositionY();
                    groupStartContentX = e.x + sx - 4;
                    groupStartContentY = e.y - TIMELINE_HEIGHT + sy;
                    groupPreviewTimeDelta = 0;
                    groupPreviewTrackDelta = 0;
                    groupArmed = true;
                    dragging = false;
                    return; // keep selection, don't forward, don't scrub playhead
                }
            }
        }

        // Only forward mouseDown to the clicked track (not all tracks)
        // This ensures only the clicked clip gets highlighted, not clips in other tracks
        if (clickedTrackIndex >= 0 && clickedTrackIndex < static_cast<int>(owner.trackLanes.size())) {
            if (auto* waveform = owner.trackLanes[clickedTrackIndex]->getWaveformComponent()) {
                try {
                    auto* lane = owner.trackLanes[clickedTrackIndex].get();
                    if (lane && lane->getParentComponent() != nullptr && lane->isShowing()) {
                        juce::MouseEvent laneEvent = e.getEventRelativeTo(lane);
                        // Forward mouseDown to check for edge clicks and clip clicks
                        lane->mouseDown(laneEvent);

                        // Check if resize was started - if so, don't update playhead
                        if (waveform->isResizingClip()) {
                            dragging = false; // Don't start playhead drag
                            return; // Resize takes priority, exit early
                        }
                    }
                } catch (...) {
                    // If forwarding fails, continue to playhead update
                }
            }
        }
    }

    // No resize was started - proceed with normal playhead update
    // Get current scroll position - this is the pixel offset of the viewport into the content
    int scrollX = owner.trackViewport.getViewPositionX();
    if (scrollX < 0) scrollX = 0;
    
    // Calculate playhead position from click X coordinate
    // e.x is the mouse X position relative to this overlay component (which covers the viewport)
    // scrollX is how far the viewport has scrolled into the content
    // So the absolute position in content space is: e.x (viewport-relative) + scrollX (content offset) - 4 (playhead margin)
    float clickPosInContent = static_cast<float>(e.x) + static_cast<float>(scrollX) - 4.0f;
    if (clickPosInContent < 0.0f) clickPosInContent = 0.0f;
    
    // Allow clicking anywhere in the scrollable container area
    // Use the actual container width to determine the maximum clickable position
    // This allows clicking beyond recorded content if the container is larger
    int containerWidth = owner.trackContainer.getWidth();
    int maxClickablePixelX = containerWidth - 4; // Account for playhead margin
    
    // Only clamp if we have a valid container width and click is beyond it
    if (containerWidth > 0 && clickPosInContent > maxClickablePixelX) {
        clickPosInContent = static_cast<float>(maxClickablePixelX);
    }
    
    int clickSample = std::max(0, static_cast<int>(clickPosInContent / PIXELS_PER_SAMPLE));
    
    // Not clicking on a clip edge - select track only if it's different from current selection
    if (!owner.playing && clickedTrackIndex >= 0 && clickedTrackIndex != owner.selectedTrackIndex) {
        owner.onTrackSelect(static_cast<size_t>(clickedTrackIndex));
    }
    
    // Always update playhead position to follow cursor
    dragging = true;
    owner.playheadPosition = clickSample;
    
    // Scroll viewport to keep playhead visible ONLY if it's actually outside visible bounds
    // This ensures clicking at a visible position doesn't cause unwanted scrolling
    int viewportWidth = owner.trackViewport.getWidth();
    int currentScrollX = owner.trackViewport.getViewPositionX();
    
    // Calculate where the playhead would appear on screen
    int playheadPixelX = static_cast<int>(clickSample * PIXELS_PER_SAMPLE) - currentScrollX + 4;
    
    // Only scroll if playhead is ACTUALLY outside the visible viewport (not just close to edge)
    // Use a small margin to prevent playhead from being right at the edge
    const int EDGE_MARGIN = 10; // Small margin to keep playhead comfortably visible
    bool needsScroll = false;
    int targetScrollX = currentScrollX;
    
    if (playheadPixelX < EDGE_MARGIN) {
        // Playhead is off the left edge - scroll left to show it
        needsScroll = true;
        targetScrollX = static_cast<int>(clickSample * PIXELS_PER_SAMPLE) - EDGE_MARGIN + 4;
        targetScrollX = std::max(0, targetScrollX);
    } else if (playheadPixelX > viewportWidth - EDGE_MARGIN) {
        // Playhead is off the right edge - scroll right to show it
        needsScroll = true;
        targetScrollX = static_cast<int>(clickSample * PIXELS_PER_SAMPLE) - viewportWidth + EDGE_MARGIN + 4;
        targetScrollX = std::max(0, targetScrollX);
        
        // Don't scroll past the container bounds
        int containerWidth = owner.trackContainer.getWidth();
        int maxScrollX = std::max(0, containerWidth - viewportWidth);
        targetScrollX = std::min(targetScrollX, maxScrollX);
    }
    
    // Only update scroll position if we actually need to scroll
    // This prevents unwanted jumps when clicking at visible positions
    if (needsScroll) {
        owner.trackViewport.setViewPosition(targetScrollX, owner.trackViewport.getViewPositionY());
    }
    
    // If playing, seek to the new position
    if (owner.playing) {
        owner.player.setPosition(static_cast<unsigned long>(owner.playheadPosition));
    }
    
    repaint();
    owner.repaint();
}

void MainComponent::PlayheadOverlay::mouseWheelMove(const juce::MouseEvent& e, const juce::MouseWheelDetails& wheel) {
    // Pass wheel events through to the track viewport for scrolling
    // Use getEventRelativeTo with safety check
    try {
        juce::MouseEvent viewportEvent = e.getEventRelativeTo(&owner.trackViewport);
        owner.trackViewport.mouseWheelMove(viewportEvent, wheel);
    } catch (...) {
        // If coordinate conversion fails, just ignore the wheel event
        // Wheel events are not critical, so it's safe to ignore
    }
}
