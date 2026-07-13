#pragma once

#include <juce_core/juce_core.h>
#include <juce_events/juce_events.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include "fx/EffectSystem.h"   // StereoBuffer
#include <vector>
#include <string>
#include <mutex>
#include <functional>
#include <cstdint>

// Renders a clip's user-facing effect chain offline, in the background, by
// shelling out to the Python pedalboard pipeline (cli_apply_fx.py). Mirrors
// VoiceToInstrumentProcessor: a worker thread drains a job queue, runs the
// subprocess (mono dry WAV in → STEREO wet WAV out), and posts the result back
// to the message thread. The C++ side never runs effect DSP itself.
class EffectRenderProcessor : private juce::Thread {
public:
    EffectRenderProcessor();
    ~EffectRenderProcessor() override;

    // WetFx  = render the effect chain (cli_apply_fx.py) -> stereo wet buffer.
    // Normalize = measure loudness (cli_normalize.py) -> a scalar gain the C++
    //             side bakes into the clip's audio (destructive, undoable).
    enum class Kind { WetFx, Normalize };

    struct Job {
        Kind kind = Kind::WetFx;
        uint64_t clipId = 0;            // stable clip identity (results routed by id)
        uint64_t fxKey = 0;             // AudioClip::fxKey() this render is for
        std::vector<float> dryData;     // copy of the clip's mono dry audio
        std::string effectsJson;        // JSON array consumed by cli_apply_fx.py
        int sampleRate = 44100;
        double targetLufs = -14.0;      // Normalize: target integrated loudness
        double peakDb = -1.0;           // Normalize: true-peak ceiling

        // WetFx: dryData is the clip's FULL base take (not just the visible window), so
        // the result becomes the full-take wet cache (fxSrc*) the clip windows from.
        // fullFp = AudioClip::fingerprintOf(fullSource), used to key fxSrc on completion.
        bool fullSource = false;
        uint64_t fullFp = 0;
    };

    // Queue a clip for rendering. Coalesces: any pending job for the same clip
    // is dropped first so we always render the newest parameters.
    void queueJob(Job job);
    void cancelJobsForClip(uint64_t clipId);
    void cancelAll();

    // Begin a fast, graceful shutdown: drop queued jobs and signal the worker to
    // exit. Any in-flight render subprocess is interrupted by the worker's poll
    // loop. Safe to call before the destructor; the destructor still joins.
    void requestShutdown();

    bool isAvailable() const { return pipelineAvailable; }

    // Called on the message thread when a WetFx job finishes.
    // (clipId, fxKey the render was for, stereo result [empty on error], error,
    //  fullSource [result is the full-take wet], fullFp [fingerprint of the full take]).
    std::function<void(uint64_t, uint64_t, StereoBuffer, std::string, bool, uint64_t)> onJobComplete;

    // Called on the message thread when a Normalize job finishes.
    // (clipId, processed mono audio [empty if !changed/error], gain dB applied,
    //  changed [false = already at target / no-op], error).
    std::function<void(uint64_t, std::vector<float>, double, bool, std::string)> onNormalizeComplete;

private:
    void run() override;
    bool processOneJob(const Job& job, StereoBuffer& out, std::string& outError);
    bool processNormalizeJob(const Job& job, std::vector<float>& outAudio,
                             double& outGainDb, bool& outChanged, std::string& outError);
    bool writeWavMono(const juce::File& file, const std::vector<float>& data, int sampleRate);
    bool readWavStereo(const juce::File& file, StereoBuffer& out);

    std::mutex queueMutex;
    std::vector<Job> jobQueue;
    juce::WaitableEvent jobAvailable;

    juce::File pythonExecutable;
    juce::File cliScript;
    juce::File cliNormalizeScript;
    bool pipelineAvailable = false;

    juce::AudioFormatManager formatManager;
};
