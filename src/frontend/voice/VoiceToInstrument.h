#pragma once

#include <juce_core/juce_core.h>
#include <juce_events/juce_events.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <vector>
#include <string>
#include <memory>
#include <mutex>
#include <functional>
#include <cstdint>
#include <atomic>

// Long-lived warm Python child (POSIX pipes + posix_spawn, defined in the .cpp).
// Owned and used exclusively by the processor's worker thread.
struct PersistentPyWorker;

class VoiceToInstrumentProcessor : private juce::Thread {
public:
    VoiceToInstrumentProcessor();
    ~VoiceToInstrumentProcessor() override;

    // Resolve the in-tree Python backend dir, src/backend (SONORA_V2I_DIR env
    // var, else walk up from this source file looking for cli/cli_convert.py).
    // Shared by the ctor and the custom-instrument menu scanner so the UI menu
    // and the Python registry always scan the SAME resources/instruments/custom
    // folder. Returns juce::File{} when no valid backend is found.
    static juce::File resolveBackendDir();

    // One detected/edited note, exchanged with the Python pipeline as JSON.
    // Times are SECONDS relative to the start of voiceData (the base/original-audio
    // domain); pitch/velocity are MIDI. The per-note editor stores notes in
    // sample-offset form on the clip and converts to/from seconds at the queue site.
    struct NoteData {
        double start = 0.0;    // seconds
        double end = 0.0;      // seconds
        int pitch = 60;        // MIDI note number (0-127) — the TARGET pitch to render
        int velocity = 90;     // MIDI velocity (1-127)

        // The RAW detected pitch the singer actually sang (before any key snap). The
        // VOICE (autotune) render shifts the raw recording by (pitch - raw);
        // instruments ignore it (they render `pitch` directly).
        int raw = 60;
    };

    struct Job {
        uint64_t clipId = 0;     // Stable clip identity - results are written back by id
        size_t trackIndex = 0;   // Hint at queue time (used only by cancelJobsForTrack)
        std::string instrument;
        std::vector<float> voiceData;  // Copy of clip audio data
        int sampleRate = 44100;
        int keyRoot = -1;        // Auto-tune root pitch class 0-11 (-1 = off)
        std::string scale = "major";  // Scale used when keyRoot >= 0

        // Per-note editor:
        //  - notesOverride non-empty => render directly from these notes
        //    (--notes-in): detection is skipped and the pitches are authoritative
        //    (no scale snap). keyRoot/scale are ignored in this mode.
        //  - detectOnly => run detection only and return the note list with no
        //    synthesis (--detect-only); resultData comes back empty.
        std::vector<NoteData> notesOverride;
        bool detectOnly = false;

        // Background/preview work (e.g. the note editor's instrument audition bank). The worker
        // always runs USER jobs (lowPriority=false) first, so a low-priority render never delays a
        // real clip conversion or note-edit render.
        bool lowPriority = false;
    };

    // Queue a clip for processing (thread-safe)
    void queueJob(Job job);

    // Cancel all pending jobs for a specific track (best-effort: jobs queued
    // when the clip was on this track are cancelled, even if the clip has
    // since moved off-track).
    void cancelJobsForTrack(size_t trackIndex);

    // Cancel all pending jobs for a specific clip id. Useful when a clip
    // moves and we are about to re-queue it under a new instrument - the
    // old instrument's job for this clip becomes stale.
    void cancelJobsForClip(uint64_t clipId);

    // Cancel all pending jobs
    void cancelAll();

    // True if a job for this clip id is currently queued OR in-flight (being processed
    // right now). Lets the UI distinguish "really converting" from a stale spinner flag
    // whose job was cancelled and will never complete (used by the conversion watchdog).
    bool hasJobForClip(uint64_t clipId) const;

    // Begin a fast, graceful shutdown: drop queued jobs and signal the worker to
    // exit. Any in-flight subprocess is interrupted by the worker's poll loop
    // (see processOneJob). Safe to call before the destructor so the kill can
    // overlap other shutdown work; the destructor still joins the thread.
    void requestShutdown();

    // Check if the pipeline is available (Python + dependencies exist)
    bool isPipelineAvailable() const { return pipelineAvailable; }

    // Callback: called on message thread when a job completes.
    // Parameters: clipId, resultData (empty on error or detect-only), errorMessage,
    // instrument, keyRoot, scale (the auto-tune key the result was built with, for
    // cache keying), and notes (the detected/used note list in SECONDS — empty on
    // error). The consumer is expected to look up the clip by clipId, since
    // track/clip indices may have changed between queue time and completion.
    // The trailing bools identify the job kind so the consumer can react:
    //  detectOnly      = detection pass (no audio; just refresh the clip's notes).
    //  fromNotesRender = rendered from an explicit edited note list (notes already
    //                    reflect the user's edits; do NOT re-detect or re-apply).
    std::function<void(uint64_t, std::vector<float>, std::string, std::string, int, std::string,
                       std::vector<NoteData>, bool /*detectOnly*/, bool /*fromNotesRender*/)> onJobComplete;

private:
    void run() override;  // juce::Thread worker loop

    // Process a single job. Returns true on success. On success outNotes holds the
    // detected/used note list (seconds); outData holds rendered audio (empty for a
    // detect-only job).
    bool processOneJob(const Job& job, std::vector<float>& outData, std::string& outError,
                       std::vector<NoteData>& outNotes);

    // Write float samples to a WAV file (mono, 16-bit PCM)
    bool writeWav(const juce::File& file, const std::vector<float>& data, int sampleRate);

    // Read a WAV file back into float samples
    bool readWav(const juce::File& file, std::vector<float>& outData);

    // ---- Persistent warm Python worker ----
    // One long-lived cli_worker.py child per processor: interpreter + imports (and,
    // lazily, the torch pitch trackers) load ONCE per session instead of per job.
    // Each request runs the exact cli_convert.execute() the one-shot path runs, on
    // the same temp-file handoff, so outputs are byte-identical — only the fixed
    // spawn/import overhead disappears. Disable with SONORA_V2I_PERSISTENT=0.
    enum class WorkerRun {
        Ok,        // result received; exitCode/stdoutStr mirror the one-shot contract
        Fallback,  // worker unusable — run THIS job via the one-shot spawn instead
        Aborted    // shutdown or per-job timeout — fail the job like a one-shot kill
    };

    // Runs one job through the worker (spawning it lazily). Worker-thread only.
    WorkerRun runJobViaWorker(const juce::StringArray& args, int& exitCode,
                              juce::String& stdoutStr);

    std::unique_ptr<PersistentPyWorker> worker;  // worker-thread owned
    std::atomic<int> workerPid { 0 };  // for requestShutdown's cross-thread SIGKILL
    int workerFailures = 0;            // 2 consecutive failures disable the worker path
    int nextWorkerRequestId = 1;
    juce::File workerScript;           // cli/cli_worker.py (beside cli_convert.py)
    bool persistentEnabled = false;

    mutable std::mutex queueMutex;   // mutable: hasJobForClip() is const but must lock
    std::vector<Job> jobQueue;
    juce::WaitableEvent jobAvailable;

    // clipId of the job the worker is processing right now (0 = idle). Set under
    // queueMutex the instant a job leaves the queue (closing the queue->in-flight gap)
    // and cleared on the worker thread once its result has been dispatched, so
    // hasJobForClip() never reports a momentary false "no job" mid-handoff.
    std::atomic<uint64_t> currentJobClipId{0};

    // Resolved paths
    juce::File pythonExecutable;
    juce::File cliScript;
    bool pipelineAvailable = false;

    // Audio format for WAV I/O
    juce::AudioFormatManager formatManager;
};
