#include "fx/EffectRenderProcessor.h"
#include "fx/CppFxChain.h"   // WetFx now renders via the in-app C++ engine (same as the live preview)
#include <algorithm>
#include <cmath>
#include <cstdlib>

namespace {
// venv interpreter path for a resolved backend dir. Duplicated (not shared)
// with VoiceToInstrument.cpp on purpose — the two backend resolvers are kept
// deliberately independent.
juce::File venvPython(const juce::File& backendDir)
{
   #if JUCE_WINDOWS
    return backendDir.getChildFile(".venv").getChildFile("Scripts").getChildFile("python.exe");
   #else
    return backendDir.getChildFile(".venv").getChildFile("bin").getChildFile("python3");
   #endif
}
} // namespace

EffectRenderProcessor::EffectRenderProcessor()
    : juce::Thread("EffectRender")
{
    formatManager.registerBasicFormats();

    // Resolve the in-tree Python backend (src/backend) — same strategy as
    // VoiceToInstrumentProcessor: honour SONORA_V2I_DIR, else walk up from
    // __FILE__ testing each ancestor for a "backend" / "src/backend" child
    // containing cli/cli_apply_fx.py.
    juce::File backendDir;
    // A backend dir counts only if it also has a built venv interpreter — a
    // clone whose venv was never created must not win over the installed copy.
    auto isValid = [](const juce::File& dir) {
        return dir.isDirectory()
            && dir.getChildFile("cli").getChildFile("cli_apply_fx.py").existsAsFile()
            && venvPython(dir).exists();
    };

    if (auto envDir = std::getenv("SONORA_V2I_DIR")) {
        juce::File candidate(juce::String::fromUTF8(envDir));
        if (isValid(candidate)) backendDir = candidate;
    }

    if (backendDir == juce::File{}) {
        juce::File cursor = juce::File(juce::String(__FILE__)).getParentDirectory();
        const juce::String names[] = { juce::String("backend"),
                                       juce::String("src/backend") };
        for (int i = 0; i < 6 && backendDir == juce::File{}; ++i) {
            for (const auto& name : names) {
                juce::File candidate = cursor.getChildFile(name);
                if (isValid(candidate)) { backendDir = candidate; break; }
            }
            juce::File parent = cursor.getParentDirectory();
            if (parent == cursor) break;
            cursor = parent;
        }
    }

    // 3. Well-known installed location (scripts/mac/install.sh copies the backend
    //    here): macOS ~/Library/Application Support/Sonora/src/backend,
    //    Windows %APPDATA%\Sonora\src\backend. Reached when the compiled-in
    //    __FILE__ path is gone (prebuilt download / relocated clone) or venv-less.
    if (backendDir == juce::File{}) {
        auto base = juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory);
       #if JUCE_MAC
        base = base.getChildFile("Application Support");
       #endif
        juce::File candidate = base.getChildFile("Sonora").getChildFile("src").getChildFile("backend");
        if (isValid(candidate)) backendDir = candidate;
    }

    if (backendDir != juce::File{}) {
        pythonExecutable = venvPython(backendDir);
        cliScript = backendDir.getChildFile("cli").getChildFile("cli_apply_fx.py");
        cliNormalizeScript = backendDir.getChildFile("cli").getChildFile("cli_normalize.py");
    }

    const bool pythonOk = pythonExecutable != juce::File{} &&
                          (pythonExecutable.existsAsFile() || pythonExecutable.exists());
    pipelineAvailable = pythonOk && cliScript.existsAsFile();

    juce::Logger::writeToLog("[EffectRender] python=" + pythonExecutable.getFullPathName() +
                             " script=" + cliScript.getFullPathName() +
                             " available=" + juce::String(pipelineAvailable ? "yes" : "no"));

    // The worker runs unconditionally: WetFx renders in-app (C++, no Python needed).
    // Only the Normalize job requires the Python pipeline (cli_normalize.py).
    startThread(juce::Thread::Priority::background);
}

EffectRenderProcessor::~EffectRenderProcessor()
{
    cancelAll();
    signalThreadShouldExit();
    jobAvailable.signal();
    stopThread(5000);
}

void EffectRenderProcessor::queueJob(Job job)
{
    // Only Normalize needs the Python pipeline; WetFx renders in-app (C++).
    if (!pipelineAvailable && job.kind == Kind::Normalize) {
        if (onNormalizeComplete) {
            auto cid = job.clipId;
            juce::MessageManager::callAsync([this, cid]() {
                if (onNormalizeComplete) onNormalizeComplete(cid, {}, 0.0, false, "Normalize pipeline not available");
            });
        }
        return;
    }
    {
        std::lock_guard<std::mutex> lock(queueMutex);
        // Coalesce: drop any stale pending job for this clip.
        jobQueue.erase(std::remove_if(jobQueue.begin(), jobQueue.end(),
                          [&](const Job& j) { return j.clipId == job.clipId; }),
                       jobQueue.end());
        jobQueue.push_back(std::move(job));
    }
    jobAvailable.signal();
}

void EffectRenderProcessor::cancelJobsForClip(uint64_t clipId)
{
    if (clipId == 0) return;
    std::lock_guard<std::mutex> lock(queueMutex);
    jobQueue.erase(std::remove_if(jobQueue.begin(), jobQueue.end(),
                      [clipId](const Job& j) { return j.clipId == clipId; }),
                   jobQueue.end());
}

void EffectRenderProcessor::cancelAll()
{
    std::lock_guard<std::mutex> lock(queueMutex);
    jobQueue.clear();
}

void EffectRenderProcessor::requestShutdown()
{
    cancelAll();
    signalThreadShouldExit();
    jobAvailable.signal();
}

void EffectRenderProcessor::run()
{
    while (!threadShouldExit()) {
        jobAvailable.wait(-1);
        if (threadShouldExit()) break;

        while (!threadShouldExit()) {
            Job currentJob;
            {
                std::lock_guard<std::mutex> lock(queueMutex);
                if (jobQueue.empty()) break;
                currentJob = std::move(jobQueue.front());
                jobQueue.erase(jobQueue.begin());
            }

            auto cid = currentJob.clipId;
            auto key = currentJob.fxKey;
            const bool fullSrc = currentJob.fullSource;
            const uint64_t fullFp = currentJob.fullFp;

            if (currentJob.kind == Kind::Normalize) {
                std::vector<float> audio;
                double gainDb = 0.0;
                bool changed = false;
                std::string errorMessage;
                processNormalizeJob(currentJob, audio, gainDb, changed, errorMessage);
                juce::MessageManager::callAsync([this, cid, gainDb, changed,
                                                 a = std::move(audio),
                                                 err = std::move(errorMessage)]() mutable {
                    if (onNormalizeComplete) onNormalizeComplete(cid, std::move(a), gainDb, changed, err);
                });
                continue;
            }

            StereoBuffer result;
            std::string errorMessage;
            bool success = processOneJob(currentJob, result, errorMessage);

            if (success) {
                juce::MessageManager::callAsync([this, cid, key, fullSrc, fullFp,
                                                 data = std::move(result)]() mutable {
                    if (onJobComplete) onJobComplete(cid, key, std::move(data), "", fullSrc, fullFp);
                });
            } else {
                juce::MessageManager::callAsync([this, cid, key, fullSrc, fullFp,
                                                 err = std::move(errorMessage)]() {
                    if (onJobComplete) onJobComplete(cid, key, {}, err, fullSrc, fullFp);
                });
            }
        }
    }
}

bool EffectRenderProcessor::processOneJob(const Job& job, StereoBuffer& out, std::string& outError)
{
    if (job.dryData.empty()) { outError = "Empty audio data"; return false; }

    // Render the effect chain in-app with the SAME C++ engine the live preview uses
    // (full quality), so the committed/baked effect is exactly the one shown while
    // dragging. No Python subprocess, so commits are near-instant.
    out = cppfx::renderChain(job.dryData, job.effectsJson, job.sampleRate);
    if (out.empty()) { outError = "No C++-renderable effects"; return false; }

    // Frame-align to the dry length so renderToBuffer's per-clip placement (which
    // iterates the dry buffer) always has a matching wet sample.
    const size_t target = job.dryData.size();
    out.left.resize(target, 0.0f);
    out.right.resize(target, 0.0f);

    juce::Logger::writeToLog("[FXDiag] processOneJob clip=" + juce::String((juce::int64)job.clipId) +
                             " C++ render in=" + juce::String((int)job.dryData.size()) +
                             " out=" + juce::String((int)out.left.size()) +
                             " effects=" + juce::String(job.effectsJson));
    return true;
}

bool EffectRenderProcessor::processNormalizeJob(const Job& job, std::vector<float>& outAudio,
                                                double& outGainDb, bool& outChanged, std::string& outError)
{
    outAudio.clear();
    outGainDb = 0.0;
    outChanged = false;
    if (job.dryData.empty()) { outError = "Empty audio data"; return false; }
    if (!cliNormalizeScript.existsAsFile()) { outError = "cli_normalize.py not found"; return false; }

    juce::File inputFile = juce::File::createTempFile(".wav");
    juce::File outputFile = juce::File::createTempFile(".wav");
    auto cleanup = [&]() { inputFile.deleteFile(); outputFile.deleteFile(); };

    if (!writeWavMono(inputFile, job.dryData, job.sampleRate)) {
        outError = "Failed to write temp WAV"; cleanup(); return false;
    }

    juce::StringArray args;
    args.add(pythonExecutable.getFullPathName());
    args.add(cliNormalizeScript.getFullPathName());
    args.add("--input");       args.add(inputFile.getFullPathName());
    args.add("--output");      args.add(outputFile.getFullPathName());
    args.add("--target-lufs"); args.add(juce::String(job.targetLufs));
    args.add("--peak-db");     args.add(juce::String(job.peakDb));

    juce::Logger::writeToLog("[FXDiag] normalizeJob clip=" + juce::String((juce::int64)job.clipId) +
                             " spawning: " + args.joinIntoString(" "));

    juce::ChildProcess process;
    if (!process.start(args)) { outError = "Failed to start normalize process"; cleanup(); return false; }
    {
        const juce::uint32 startMs = juce::Time::getMillisecondCounter();
        bool aborted = false;
        while (process.isRunning()) {
            if (threadShouldExit()) { aborted = true; break; }
            if (juce::Time::getMillisecondCounter() - startMs > 60000u) { aborted = true; break; }
            juce::Thread::sleep(20);
        }
        if (aborted) { process.kill(); outError = "Normalize cancelled or timed out"; cleanup(); return false; }
    }

    int exitCode = process.getExitCode();
    juce::String stdoutStr = process.readAllProcessOutput();

    juce::Logger::writeToLog("[FXDiag] normalizeJob clip=" + juce::String((juce::int64)job.clipId) +
                             " exit=" + juce::String(exitCode) +
                             " stdout(<=300)='" + stdoutStr.substring(0, 300) + "'");

    // cli_normalize.py always exits 0 with metadata + a processed WAV (even on
    // internal fallbacks); parse defensively and treat anything off as a no-op.
    juce::var jsonResult = juce::JSON::parse(stdoutStr);
    if (!jsonResult.isObject()) {
        outError = "Normalize produced no metadata (exit " + std::to_string(exitCode) + ")";
        cleanup(); return false;
    }
    outGainDb  = jsonResult.hasProperty("gain_db") ? static_cast<double>(jsonResult["gain_db"]) : 0.0;
    outChanged = jsonResult.hasProperty("changed") && static_cast<bool>(jsonResult["changed"]);

    if (!outChanged) { cleanup(); return true; }  // already at target: nothing to apply

    if (!outputFile.existsAsFile()) { outError = "No normalize output produced"; cleanup(); return false; }
    StereoBuffer wav;
    if (!readWavStereo(outputFile, wav)) { outError = "Failed to read normalize output"; cleanup(); return false; }
    cleanup();

    outAudio = std::move(wav.left);                 // output is mono
    outAudio.resize(job.dryData.size(), 0.0f);      // frame-align to the clip's length
    return true;
}

bool EffectRenderProcessor::writeWavMono(const juce::File& file,
                                         const std::vector<float>& data, int sampleRate)
{
    juce::WavAudioFormat wavFormat;
    std::unique_ptr<juce::OutputStream> outputStream = std::make_unique<juce::FileOutputStream>(file);
    if (dynamic_cast<juce::FileOutputStream*>(outputStream.get())->failedToOpen())
        return false;

    auto options = juce::AudioFormatWriterOptions()
        .withSampleRate(static_cast<double>(sampleRate))
        .withNumChannels(1)
        .withBitsPerSample(24);   // 24-bit so destructive normalize round-trips losslessly
    auto writer = wavFormat.createWriterFor(outputStream, options);
    if (!writer) return false;

    juce::AudioBuffer<float> buffer(1, static_cast<int>(data.size()));
    buffer.copyFrom(0, 0, data.data(), static_cast<int>(data.size()));
    return writer->writeFromAudioSampleBuffer(buffer, 0, static_cast<int>(data.size()));
}

bool EffectRenderProcessor::readWavStereo(const juce::File& file, StereoBuffer& out)
{
    std::unique_ptr<juce::AudioFormatReader> reader(formatManager.createReaderFor(file));
    if (!reader) return false;

    int numSamples = static_cast<int>(reader->lengthInSamples);
    if (numSamples <= 0) return false;

    juce::AudioBuffer<float> buffer(static_cast<int>(reader->numChannels), numSamples);
    reader->read(&buffer, 0, numSamples, 0, true, true);

    out.left.resize(numSamples);
    out.right.resize(numSamples);
    const float* L = buffer.getReadPointer(0);
    const float* R = (reader->numChannels >= 2) ? buffer.getReadPointer(1) : L;
    std::copy(L, L + numSamples, out.left.begin());
    std::copy(R, R + numSamples, out.right.begin());
    return true;
}
