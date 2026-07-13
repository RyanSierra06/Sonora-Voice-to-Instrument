#pragma once

#include <juce_core/juce_core.h>
#include <juce_events/juce_events.h>
#include "fx/EffectSystem.h"   // StereoBuffer, AudioEffect
#include <vector>
#include <string>
#include <mutex>
#include <memory>
#include <functional>
#include <cstdint>

// In-process LIVE preview of a clip's effect chain. While the user drags an
// effects slider, MainComponent enqueues the clip's mono dry audio + the same
// effectsJson the HQ pedalboard path uses; this worker runs the EXISTING C++
// juce::dsp effect classes (src/effects/*) over the whole clip and posts back a
// stereo preview buffer. It is fast (single-digit ms for a few-second clip), so
// the clip's waveform reshapes and (during playback) the audio morphs in real
// time, then snaps to the HQ pedalboard render when that lands.
//
// Sibling of EffectRenderProcessor, but:
//   * runs C++ DSP itself instead of shelling out to Python,
//   * SINGLE-SLOT job (a newer enqueue overwrites the pending one) so a fast
//     drag never backs up — only the latest params are ever rendered,
//   * keeps a PERSISTENT prepared chain, rebuilt only when the set of effects
//     changes, so heavy prepares (reverb delay-line alloc) aren't paid per tick.
//
// All nine canonical panel effects are previewed: Reverb, Distortion, Chorus,
// Delay, Filter, Equalizer, Tremolo, Phaser, and Pitch (the pitch shifter's
// internal latency is flushed + trimmed in renderJob so it aligns). Any other
// serialized type (lofi/tape/telephone/flanger/autopan/etc.) has no C++ preview
// DSP and is skipped; if a clip's only active effects are non-previewable, the
// result is empty and no live preview is shown (HQ-on-release for those).
class LiveFxPreviewProcessor : private juce::Thread {
public:
    LiveFxPreviewProcessor();
    ~LiveFxPreviewProcessor() override;

    struct Job {
        uint64_t clipId = 0;            // stable clip identity (results routed by id)
        uint64_t previewKey = 0;        // AudioClip::fxKey() at enqueue time (stale check)

        // The clip's mono dry audio, shared (not copied) per tick: the message
        // thread snapshots clip.data into a shared_ptr ONCE per gesture, so every
        // enqueue is just a refcount bump. Stable pointer identity also lets the
        // worker cache the decimated copy across ticks.
        std::shared_ptr<const std::vector<float>> dryData;
        std::string effectsJson;        // same JSON array the HQ path serializes
        int sampleRate = 44100;

        // Location hints (validated against clipId by the message thread) so result
        // routing is O(1) instead of scanning every clip in the project.
        size_t trackIdx = 0;
        int    clipIdx  = -1;

        // false = fast (during-motion, cheaper budget); true = full quality (at-rest
        // settle + commit), byte-identical to the committed render.
        bool   fullQuality = false;
    };

    // Enqueue a preview render. Overwrites any pending job (single-slot coalesce).
    void queuePreview(Job job);

    // Drop the pending job (clip switch / panel close). Does not touch a job
    // already mid-render; the message-thread guard drops a now-stale result.
    void cancel();

    // Fast, graceful shutdown before the destructor (which still joins).
    void requestShutdown();

    // Called on the message thread when a render finishes. An EMPTY result means
    // "nothing previewable" — the caller should leave/clear the preview so the
    // clip falls back to dry/HQ. trackIdx/clipIdx are the (unvalidated) hints.
    std::function<void(uint64_t /*clipId*/, uint64_t /*previewKey*/, StereoBuffer /*result*/,
                       size_t /*trackIdx*/, int /*clipIdx*/)> onPreviewComplete;

private:
    void run() override;
    void renderJob(const Job& job, StereoBuffer& out);

    std::mutex jobMutex;
    Job pendingJob;
    bool hasPending = false;
    juce::WaitableEvent jobAvailable;

    // Worker-thread-only. Persistent prepared chain + the signature (ordered list
    // of previewable effect types + decimation factor) it was built for; rebuilt
    // only when that changes.
    std::vector<std::shared_ptr<AudioEffect>> previewChain;
    juce::String chainSignature;

    // Worker-thread-only scratch reuse + decimated-dry cache (avoid per-tick
    // allocation and re-box-averaging when the dry/F are unchanged across a drag).
    juce::AudioBuffer<float> workBuf;                       // reused render scratch
    std::shared_ptr<const std::vector<float>> cachedDryPtr; // identity of cachedDecimated's source
    int cachedDecF = 0;                                     // decimation factor it was built for
    std::vector<float> cachedDecimated;                     // decimated dry at factor cachedDecF

    // The render core is shared with CppFxChain (cppfx::decimationFactor / kBlockSize).
    // The preview uses the lighter kPreviewBudget for the DISPLAYED waveform; the
    // committed fxDisplay renders through the same budget (renderDisplayMono) so they
    // are byte-identical. The played/baked audio uses kWeightedBudget separately.
};
