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

void MainComponent::onClearTrack(size_t trackIndex) {
    if (trackIndex < tracks.size()) {
        // Save undo state before clearing
        saveUndoState("Clear track");

        // Cancel any queued conversion jobs for this track so the track
        // doesn't stay stuck in the "converting" state after its clips go away.
        if (instrumentProcessor) {
            instrumentProcessor->cancelJobsForTrack(trackIndex);
        }

        // Clear all clips from the track
        tracks[trackIndex].clips.clear();

        // Hide the converting overlay - no clips left means nothing to convert.
        refreshTrackOverlay(trackIndex);

        // Update the waveform component directly
        if (trackIndex < trackLanes.size()) {
            if (auto* waveform = trackLanes[trackIndex]->getWaveformComponent()) {
                waveform->setRecording(false);
            }
            trackLanes[trackIndex]->resized();
        }

        // Update control panel to show "Empty" state
        if (trackIndex < trackControlPanels.size()) {
            trackControlPanels[trackIndex]->repaint();
        }

        // Update container size and resize all track lanes
        updateTrackContainerSize();
        int containerWidth = trackContainer.getWidth();
        for (size_t i = 0; i < trackLanes.size(); i++) {
            auto bounds = trackLanes[i]->getBounds();
            trackLanes[i]->setBounds(0, bounds.getY(), containerWidth, bounds.getHeight());
        }

        // Rebuild player tracks
        if (playing || recording) {
            rebuildPlayerTracksInPlace();
        } else {
            player.clearTracks();
            for (const auto& track : tracks) {
                auto rendered = track.renderToBuffer();
                if (!rendered.empty()) {
                    player.addTrack(rendered, track.volume, track.muted);
                }
            }
        }

        updateTrackContainerSize();
    }
}

void MainComponent::onClearClick() {
    // Save undo state before clearing all
    saveUndoState("Clear all tracks");

    // Drop any user-requested timeline extension (from dragging the bottom
    // scrollbar to the far right) so a cleared project no longer asks for it.
    requestedTimelineWidth = 0;

    // Clear all track clips (keep tracks, just clear audio)
    for (size_t i = 0; i < tracks.size(); i++) {
        // Cancel any queued conversion jobs for this track so cleared tracks
        // don't stay stuck in the "converting" state.
        if (instrumentProcessor) {
            instrumentProcessor->cancelJobsForTrack(i);
        }

        tracks[i].clips.clear();

        // Hide the converting overlay - no clips left means nothing to convert.
        refreshTrackOverlay(i);

        // Update each waveform component directly
        if (i < trackLanes.size()) {
            if (auto* waveform = trackLanes[i]->getWaveformComponent()) {
                waveform->setRecording(false);
                waveform->repaint();
            }
        }

        // Update control panels
        if (i < trackControlPanels.size()) {
            trackControlPanels[i]->repaint();
        }
    }

    if (playing || recording) {
        rebuildPlayerTracksInPlace();
    } else {
        player.clearTracks();
    }

    // Update container size and resize all track lanes to fill width
    updateTrackContainerSize();
    int containerWidth = trackContainer.getWidth();
    for (size_t i = 0; i < trackLanes.size(); i++) {
        auto bounds = trackLanes[i]->getBounds();
        trackLanes[i]->setBounds(0, bounds.getY(), containerWidth, bounds.getHeight());
    }
}

void MainComponent::onAddTrackClick() {
    saveUndoState("Add track");

    TrackInfo newTrack;
    newTrack.name = "Track " + std::to_string(tracks.size() + 1);
    newTrack.muted = false;
    newTrack.solo = false;
    newTrack.volume = 1.0f;
    newTrack.color = DAWColors::waveform;

    tracks.push_back(newTrack);
    selectedTrackIndex = static_cast<int>(tracks.size() - 1);
    renumberTracks(); // Ensure sequential numbering
    updateTrackLanes();
    // Follow the user down to the new track if it would land off-screen.
    scrollToRevealTrack(tracks.size() - 1);
}

void MainComponent::renumberTracks() {
    // Renumber all tracks sequentially from 1 to N
    for (size_t i = 0; i < tracks.size(); i++) {
        tracks[i].name = "Track " + std::to_string(i + 1);
    }
}

void MainComponent::onRemoveTrackClick() {
    if (tracks.size() > 1) {
        // Save undo state before removing
        saveUndoState("Remove track");

        // Remove the selected track
        int trackToRemove = selectedTrackIndex >= 0 ? selectedTrackIndex : static_cast<int>(tracks.size() - 1);

        if (trackToRemove >= 0 && trackToRemove < static_cast<int>(tracks.size())) {
            tracks.erase(tracks.begin() + trackToRemove);

            // Update selected track index
            if (selectedTrackIndex >= static_cast<int>(tracks.size())) {
                selectedTrackIndex = static_cast<int>(tracks.size() - 1);
            }

            // Rebuild player
            if (playing || recording) {
                rebuildPlayerTracksInPlace();
            } else {
                player.clearTracks();
                for (const auto& track : tracks) {
                    auto rendered = track.renderToBuffer();
                    if (!rendered.empty()) {
                        player.addTrack(rendered);
                    }
                }
            }

            renumberTracks(); // Ensure sequential numbering
            updateTrackLanes();
            updateTrackContainerSize();

            statusLabel->setText("Removed track", juce::dontSendNotification);
            statusLabel->setColour(juce::Label::textColourId, DAWColors::warning);
        }
    } else if (tracks.size() <= 1) {
        statusLabel->setText("Cannot remove last track", juce::dontSendNotification);
        statusLabel->setColour(juce::Label::textColourId, DAWColors::warning);
    }
}

void MainComponent::onDeleteClip(size_t trackIndex, int clipIndex) {
    if (trackIndex >= tracks.size()) return;
    if (clipIndex < 0 || clipIndex >= static_cast<int>(tracks[trackIndex].clips.size())) return;
    
    // Save undo state
    saveUndoState("Delete clip");

    // Clear or adjust clip selection if needed
    if (static_cast<int>(trackIndex) == selectedTrackIndex) {
        if (clipIndex == selectedClipIndex) {
            // Deleted the selected clip - clear selection
            selectedClipIndex = -1;
            if (trackIndex < trackLanes.size()) {
                if (auto* waveform = trackLanes[trackIndex]->getWaveformComponent()) {
                    waveform->setSelectedClipIndex(-1);
                }
            }
        } else if (clipIndex < selectedClipIndex) {
            // Deleted a clip before the selected one - adjust index
            selectedClipIndex--;
            if (trackIndex < trackLanes.size()) {
                if (auto* waveform = trackLanes[trackIndex]->getWaveformComponent()) {
                    waveform->setSelectedClipIndex(selectedClipIndex);
                }
            }
        }
    }

    // Cancel any queued/in-flight conversion job for this clip so a deleted
    // clip doesn't keep the track stuck in the "converting" state. If the job
    // is already running in the Python subprocess, its result will be dropped
    // by the "clip was deleted while in flight" guard in onJobComplete.
    const uint64_t deletedClipId = tracks[trackIndex].clips[clipIndex].clipId;
    if (deletedClipId != 0 && instrumentProcessor) {
        instrumentProcessor->cancelJobsForClip(deletedClipId);
    }

    // Remove the clip
    tracks[trackIndex].clips.erase(tracks[trackIndex].clips.begin() + clipIndex);

    // Hide the converting overlay once no clips on this track are queued/processing.
    refreshTrackOverlay(trackIndex);

    // Update waveform
    if (trackIndex < trackLanes.size()) {
        if (auto* waveform = trackLanes[trackIndex]->getWaveformComponent()) {
            waveform->repaint();
        }
    }

    // Rebuild player (only the edited track's buffer when playing, so playback never hitches)
    if (playing || recording) {
        refreshPlayerTracksAfterEdit({trackIndex});
    } else {
        player.clearTracks();
        for (const auto& track : tracks) {
            auto rendered = track.renderToBuffer();
            if (!rendered.empty()) {
                player.addTrack(rendered);
            }
        }
    }

    updateTrackContainerSize();

    statusLabel->setText("Deleted clip", juce::dontSendNotification);
    statusLabel->setColour(juce::Label::textColourId, getAccentColor());
}

void MainComponent::onDeleteSelectedClips() {
    // MULTI-SELECTION: remove every selected clip across all tracks in one undo step.
    if (selectedClipIds.empty()) return;

    saveUndoState("Delete clips");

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
    // Erasing shifts indices, so a stale single-clip highlight would light up the wrong clip.
    if (selectedTrackIndex >= 0 && static_cast<size_t>(selectedTrackIndex) < trackLanes.size())
        if (auto* waveform = trackLanes[selectedTrackIndex]->getWaveformComponent())
            waveform->setSelectedClipIndex(-1);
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

    statusLabel->setText("Deleted " + juce::String(removed) + (removed == 1 ? " clip" : " clips"),
                         juce::dontSendNotification);
    statusLabel->setColour(juce::Label::textColourId, getAccentColor());
}

int MainComponent::resolveEditTargetClip(size_t trackIndex) const {
    if (trackIndex >= tracks.size()) return -1;

    // The selected (clicked) clip wins whenever it's on this track — the playhead moving
    // off it during playback must not redirect the action to a different clip.
    if (selectedTrackIndex == static_cast<int>(trackIndex) &&
        selectedClipIndex >= 0 &&
        selectedClipIndex < static_cast<int>(tracks[trackIndex].clips.size())) {
        return selectedClipIndex;
    }

    // No selection on this track: fall back to the clip under the playhead
    const auto& clips = tracks[trackIndex].clips;
    for (int i = 0; i < static_cast<int>(clips.size()); i++) {
        int clipStart = clips[i].startPosition;
        int clipEnd = clipStart + clips[i].getRenderLength();  // stretch-aware (render length)

        if (playheadPosition >= clipStart && playheadPosition < clipEnd) {
            return i;
        }
    }
    return -1;
}

void MainComponent::onDeleteClipAtPlayhead(size_t trackIndex) {
    // A mass-selection takes priority: the trash button deletes the whole selection
    // (across all tracks), not just this track's target clip.
    if (!selectedClipIds.empty()) {
        onDeleteSelectedClips();
        return;
    }

    if (trackIndex >= tracks.size()) return;

    int clipToDelete = resolveEditTargetClip(trackIndex);
    if (clipToDelete >= 0) {
        onDeleteClip(trackIndex, clipToDelete);
    } else {
        statusLabel->setText("No clip selected or at playhead", juce::dontSendNotification);
        statusLabel->setColour(juce::Label::textColourId, DAWColors::textDim);
    }
}

void MainComponent::handleClipCollisions(size_t trackIndex, const AudioClip& newClip,
                                         const std::set<uint64_t>* protectedIds) {
    if (trackIndex >= tracks.size()) return;
    if (newClip.data.empty()) return;

    auto& trackClips = tracks[trackIndex].clips;
    int newClipStart = newClip.startPosition;
    // Footprints are measured in render/timeline space (getRenderLength), so tempo-stretched
    // clips — whose data.size() is unchanged but whose on-track length is not — carve correctly.
    // Identity to the old base-length math for normal-speed clips (getRenderLength == data.size()).
    int newClipEnd = newClipStart + newClip.getRenderLength();

    // Fragments created by splits, so we can re-drive their conversion after the
    // loop (resolved by stable id, since indices shift as we erase/insert).
    std::vector<uint64_t> fragmentIds;

    // Process clips in reverse order to safely remove/split while iterating
    for (int i = static_cast<int>(trackClips.size()) - 1; i >= 0; i--) {
        if (i < 0 || i >= static_cast<int>(trackClips.size())) continue;

        auto& existingClip = trackClips[i];
        if (existingClip.data.empty()) continue;

        // Never split/trim a protected clip (e.g. a fellow group member being moved or
        // pasted) — the group behaves as one large clip and only carves out other clips.
        if (protectedIds && protectedIds->count(existingClip.clipId) > 0) continue;

        int existingStart = existingClip.startPosition;
        int existingEnd = existingStart + existingClip.getRenderLength();

        // Fragments below are sliced from base `data`, but the offsets we compute are in
        // render/timeline space. Convert: base = render * playbackSpeed (data.size() == render*speed).
        // Identity when the clip plays at normal speed.
        const double exSpeed = existingClip.isSpeedNormal() ? 1.0 : static_cast<double>(existingClip.playbackSpeed);
        auto toBase = [&](int renderOff) { return static_cast<int>(std::lround(renderOff * exSpeed)); };
        const int exBaseLen = static_cast<int>(existingClip.data.size());

        // Check if clips overlap
        bool overlaps = !(newClipEnd <= existingStart || newClipStart >= existingEnd);

        if (overlaps) {
            // The existing clip is about to be erased or replaced by new-id
            // fragments, so its stable id disappears — cancel any queued/in-flight
            // conversion job for it so a deleted/replaced clip can't keep the
            // track stuck in the "converting" state.
            if (instrumentProcessor && existingClip.clipId != 0) {
                instrumentProcessor->cancelJobsForClip(existingClip.clipId);
            }

            // Case 1: New clip completely covers existing clip
            if (newClipStart <= existingStart && newClipEnd >= existingEnd) {
                // Remove the existing clip entirely
                trackClips.erase(trackClips.begin() + i);
            }
            // Case 2: New clip is completely inside existing clip
            else if (newClipStart > existingStart && newClipEnd < existingEnd) {
                // Split existing clip into 3 parts: before, after (middle is replaced by new clip)
                int beforeLength = newClipStart - existingStart;   // render-space
                int afterStart = newClipEnd;                       // timeline position
                int afterLength = existingEnd - newClipEnd;        // render-space
                int rightDataStart = toBase(newClipEnd - existingStart);  // base-data index
                int rightDataLength = exBaseLen - rightDataStart;         // base-data length

                // Create left part (before new clip)
                if (beforeLength > 0) {
                    AudioClip leftClip = makeClipFragment(existingClip, 0, toBase(beforeLength), existingStart);

                    // Create right part (after new clip)
                    if (afterLength > 0) {
                        AudioClip rightClip = makeClipFragment(existingClip, rightDataStart, rightDataLength, afterStart);
                        // Replace existing clip with left part, add right part
                        trackClips[i] = leftClip;
                        trackClips.push_back(rightClip);
                        fragmentIds.push_back(leftClip.clipId);
                        fragmentIds.push_back(rightClip.clipId);
                    } else {
                        // No right part, just keep left part
                        trackClips[i] = leftClip;
                        fragmentIds.push_back(leftClip.clipId);
                    }
                } else {
                    // No left part
                    if (afterLength > 0) {
                        // Only right part remains
                        AudioClip rightClip = makeClipFragment(existingClip, rightDataStart, rightDataLength, afterStart);
                        trackClips[i] = rightClip;
                        fragmentIds.push_back(rightClip.clipId);
                    } else {
                        // New clip completely replaces existing clip
                        trackClips.erase(trackClips.begin() + i);
                    }
                }
            }
            // Case 3: New clip overlaps from the left (covers start of existing clip)
            else if (newClipStart <= existingStart && newClipEnd < existingEnd) {
                // Keep only the right part of existing clip
                int remainingStart = newClipEnd;                   // timeline position
                int remainingLength = existingEnd - newClipEnd;    // render-space

                if (remainingLength > 0) {
                    int dataStart = toBase(newClipEnd - existingStart);   // base-data index
                    AudioClip remainingClip = makeClipFragment(existingClip, dataStart, exBaseLen - dataStart, remainingStart);
                    trackClips[i] = remainingClip;
                    fragmentIds.push_back(remainingClip.clipId);
                } else {
                    // New clip completely covers existing clip
                    trackClips.erase(trackClips.begin() + i);
                }
            }
            // Case 4: New clip overlaps from the right (covers end of existing clip)
            else if (newClipStart > existingStart && newClipEnd >= existingEnd) {
                // Keep only the left part of existing clip
                int remainingLength = newClipStart - existingStart;   // render-space

                if (remainingLength > 0) {
                    AudioClip remainingClip = makeClipFragment(existingClip, 0, toBase(remainingLength), existingStart);
                    trackClips[i] = remainingClip;
                    fragmentIds.push_back(remainingClip.clipId);
                } else {
                    // New clip completely covers existing clip
                    trackClips.erase(trackClips.begin() + i);
                }
            }
        }
    }

    // Re-drive conversion for the fragments. processClipForInstrument is
    // idempotent: Voice tracks no-op (and clear state), already-converted
    // fragments hit the cache (no Python), and unconverted voice fragments
    // queue a fresh job from their sliced originalData. This keeps every clip
    // on an instrument track converging to instrument audio and keeps the
    // overlay accurate.
    for (uint64_t fragId : fragmentIds) {
        for (size_t c = 0; c < trackClips.size(); ++c) {
            if (trackClips[c].clipId == fragId) {
                processClipForInstrument(trackIndex, c);
                break;
            }
        }
    }
}
