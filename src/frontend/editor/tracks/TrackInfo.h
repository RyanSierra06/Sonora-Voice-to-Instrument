#pragma once

#include "editor/clips/AudioClip.h"

struct TrackInfo {
    std::vector<AudioClip> clips;  // Multiple clips per track
    std::string name;
    bool muted;
    bool solo;
    float volume; // 0.0 to 1.0
    juce::Colour color;
    std::string instrumentName = "Voice";  // "Voice" = no processing, otherwise instrument name

    // Effect routing (FL Studio style)
    size_t mixerTrackIndex = 0;  // Index into MainComponent::mixerTracks

    // Helper: get the total length of all clips (for timeline)
    int getTotalLength() const {
        int maxEnd = 0;
        for (const auto& clip : clips) {
            maxEnd = std::max(maxEnd, clip.getEndPosition());
        }
        return maxEnd;
    }
    
    // Helper: render all clips into a single STEREO buffer for playback/export
    // (with the volume envelope + clip volume applied). Each clip uses its pedalboard-
    // rendered stereo wet buffer when current; otherwise the dry mono signal centred in
    // both channels. Visuals must NOT call this (it can touch the speed cache).
    StereoBuffer renderToBuffer() const {
        if (clips.empty()) return {};
        int totalLength = getTotalLength();
        StereoBuffer buffer;
        buffer.resize(static_cast<size_t>(totalLength), 0.0f);
        for (const auto& clip : clips) mixClipInto(buffer, clip, totalLength);
        return buffer;
    }

    // Mix ONE clip's contribution (effects/envelope/volume/position) into an
    // existing buffer. Factored out of renderToBuffer so the live-preview audio
    // swap can re-mix just the edited clip on top of a cached base mix.
    void mixClipInto(StereoBuffer& buffer, const AudioClip& clip, int totalLength) const {
        // Play the stretched view when the clip has a non-1.0 speed; the volume
        // envelope is defined in base-`data` samples, so map render index back to base.
        const std::vector<float>& pd = clip.getPlaybackData();  // mono dry (stretched when tempo != 1)

        // Source priority: live preview > HQ wet > dry. Both wet tiers are rendered on
        // getPlaybackData() (the post-stretch buffer), so they're render-length and apply
        // at ANY tempo: wl[i] indexes the same render sample as pd[i]. The preview
        // (transient, dialled-in while dragging) takes precedence so the user hears the
        // morph immediately, then snaps to the HQ wet when it lands.
        const bool usePreview = clip.fxPreviewValid();
        const bool wet        = clip.fxCurrent();
        const std::vector<float>& wl = usePreview ? clip.fxPreviewLeft
                                      : wet        ? clip.fxLeft  : pd;
        const std::vector<float>& wr = usePreview ? clip.fxPreviewRight
                                      : wet        ? clip.fxRight : pd;
        for (size_t i = 0; i < pd.size(); i++) {
            int pos = clip.startPosition + static_cast<int>(i);
            if (pos >= 0 && pos < totalLength) {
                int baseIdx = clip.isSpeedNormal()
                    ? static_cast<int>(i)
                    : static_cast<int>(std::lround(static_cast<double>(i) * clip.playbackSpeed));
                float g = clip.getEnvelopeGainAtPosition(baseIdx) * clip.getFadeGainAtPosition(baseIdx) * clip.clipVolume;
                buffer.left[pos]  += wl[i] * g;
                buffer.right[pos] += wr[i] * g;
            }
        }
    }

    // Render every clip EXCEPT the one with skipClipId — the "base mix" the live
    // preview caches once per gesture, so each audio swap only re-mixes the edited
    // clip on top (O(edited clip) instead of O(whole track)).
    StereoBuffer renderToBufferExcluding(uint64_t skipClipId) const {
        if (clips.empty()) return {};
        int totalLength = getTotalLength();
        StereoBuffer buffer;
        buffer.resize(static_cast<size_t>(totalLength), 0.0f);
        for (const auto& clip : clips)
            if (clip.clipId != skipClipId) mixClipInto(buffer, clip, totalLength);
        return buffer;
    }
};

// Undo state snapshot — a FULL snapshot of the track structure so undo/redo can
// restore add/remove-track operations and all per-track metadata, not just clips.
// Everything reverts together: a clip's effect chain, cached wet render, volume
// envelope and clip volume are all part of the snapshot. Effects are deep-copied on
// snapshot/restore (they're shared_ptrs) so a snapshot stays independent of later live
// edits; the wet cache is reconciled after restore via applyAllClipEffectsToPlayer.
struct UndoState {
    std::vector<TrackInfo> tracks;     // whole structure: clips + all track metadata
    int selectedTrackIndex = -1;
    int selectedClipIndex  = -1;
    std::string description;
};
