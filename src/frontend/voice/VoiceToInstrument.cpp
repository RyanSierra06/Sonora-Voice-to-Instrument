#include "voice/VoiceToInstrument.h"
#include <cstdlib>
#include <cerrno>
#include "voice/PersistentPyWorker.h"

namespace {
// venv interpreter path for a resolved backend dir. Duplicated (not shared)
// with EffectRenderProcessor.cpp on purpose — the two backend resolvers are
// kept deliberately independent.
juce::File venvPython(const juce::File& backendDir)
{
   #if JUCE_WINDOWS
    return backendDir.getChildFile(".venv").getChildFile("Scripts").getChildFile("python.exe");
   #else
    return backendDir.getChildFile(".venv").getChildFile("bin").getChildFile("python3");
   #endif
}
} // namespace

// Resolve the in-tree Python backend (src/backend). Strategy:
// 1. Honour SONORA_V2I_DIR env var if it points to a valid backend dir.
// 2. Walk up from __FILE__ (compile-time path, .../src/frontend/voice/)
//    testing each ancestor for a "backend" or "src/backend" child that
//    contains cli_convert.py. Normally found at hop 2 (ancestor = src/,
//    child = backend/); the "src/backend" form matches from the repo root
//    and above.
// 3. Well-known installed location (scripts/install.sh) — see below.
juce::File VoiceToInstrumentProcessor::resolveBackendDir()
{
    juce::File backendDir;

    // A backend dir counts only if it also has a built venv interpreter — a
    // clone whose venv was never created must not win over the installed copy.
    auto isValidBackendDir = [](const juce::File& dir) {
        return dir.isDirectory()
            && dir.getChildFile("cli").getChildFile("cli_convert.py").existsAsFile()
            && venvPython(dir).exists();
    };

    if (auto envDir = std::getenv("SONORA_V2I_DIR")) {
        juce::File candidate(juce::String::fromUTF8(envDir));
        if (isValidBackendDir(candidate)) {
            backendDir = candidate;
        }
    }

    if (backendDir == juce::File{}) {
        juce::File sourceFile(juce::String(__FILE__));
        juce::File cursor = sourceFile.getParentDirectory();
        const juce::String candidateNames[] = {
            juce::String("backend"),
            juce::String("src/backend"),
        };
        for (int i = 0; i < 6 && backendDir == juce::File{}; ++i) {
            for (const auto& name : candidateNames) {
                juce::File candidate = cursor.getChildFile(name);
                if (isValidBackendDir(candidate)) {
                    backendDir = candidate;
                    break;
                }
            }
            juce::File parent = cursor.getParentDirectory();
            if (parent == cursor) break; // reached filesystem root
            cursor = parent;
        }
    }

    // 3. Well-known installed location (scripts/install.sh copies the backend
    //    here): macOS ~/Library/Application Support/Sonora/src/backend,
    //    Windows %APPDATA%\Sonora\src\backend. Reached when the compiled-in
    //    __FILE__ path is gone (prebuilt download / relocated clone) or venv-less.
    if (backendDir == juce::File{}) {
        auto base = juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory);
       #if JUCE_MAC
        base = base.getChildFile("Application Support");
       #endif
        juce::File candidate = base.getChildFile("Sonora").getChildFile("src").getChildFile("backend");
        if (isValidBackendDir(candidate)) backendDir = candidate;
    }

    return backendDir;
}

VoiceToInstrumentProcessor::VoiceToInstrumentProcessor()
    : juce::Thread("VoiceToInstrument")
{
    formatManager.registerBasicFormats();

    juce::File voiceToInstrumentDir = resolveBackendDir();

    if (voiceToInstrumentDir != juce::File{}) {
        pythonExecutable = venvPython(voiceToInstrumentDir);
        cliScript = voiceToInstrumentDir.getChildFile("cli").getChildFile("cli_convert.py");
        workerScript = voiceToInstrumentDir.getChildFile("cli").getChildFile("cli_worker.py");
    }

    // Persistent warm worker: on unless SONORA_V2I_PERSISTENT=0 (or the script is
    // missing, in which case every job just takes the one-shot path as before).
    {
        const char* env = std::getenv("SONORA_V2I_PERSISTENT");
        persistentEnabled = (env == nullptr || juce::String(env) != "0")
                            && workerScript.existsAsFile();
      #if defined(_WIN32)
        persistentEnabled = false;  // no POSIX warm worker on Windows; use one-shot path
      #endif
    }

    // Check if pipeline is available. Use existsAsFile-or-symlink check for the
    // python interpreter since some venvs symlink it to a system python.
    const bool pythonOk = pythonExecutable != juce::File{} &&
                          (pythonExecutable.existsAsFile() || pythonExecutable.exists());
    pipelineAvailable = pythonOk && cliScript.existsAsFile();

    juce::Logger::writeToLog("[VoiceToInstrument] backendDir=" + voiceToInstrumentDir.getFullPathName() +
                              " python=" + pythonExecutable.getFullPathName() +
                              " script=" + cliScript.getFullPathName() +
                              " available=" + juce::String(pipelineAvailable ? "yes" : "no"));

    if (pipelineAvailable) {
        startThread(juce::Thread::Priority::background);
    }
}

VoiceToInstrumentProcessor::~VoiceToInstrumentProcessor()
{
    cancelAll();
    signalThreadShouldExit();
    // Kill the persistent child first so an in-flight job can't hold stopThread's
    // join: the worker thread's 20ms read poll sees EOF immediately. The pid stays
    // valid (zombie) until PersistentPyWorker::kill() reaps it below.
  #if !defined(_WIN32)
    if (const int p = workerPid.load(); p > 0) ::kill(static_cast<pid_t>(p), SIGKILL);
  #endif
    jobAvailable.signal();
    stopThread(5000);
    worker.reset();  // reaps the child (explicit for clarity; the member dtor would too)
}

void VoiceToInstrumentProcessor::queueJob(Job job)
{
    if (!pipelineAvailable) {
        // Post error immediately
        if (onJobComplete) {
            auto cid = job.clipId;
            auto instr = job.instrument;
            auto kroot = job.keyRoot;
            auto scl = job.scale;
            const bool detectOnly = job.detectOnly;
            const bool fromNotesRender = !job.notesOverride.empty();
            juce::MessageManager::callAsync([this, cid, instr, kroot, scl, detectOnly, fromNotesRender]() {
                if (onJobComplete)
                    onJobComplete(cid, {}, "Voice-to-instrument pipeline not available", instr, kroot, scl,
                                  {}, detectOnly, fromNotesRender);
            });
        }
        return;
    }

    {
        std::lock_guard<std::mutex> lock(queueMutex);
        jobQueue.push_back(std::move(job));
    }
    jobAvailable.signal();
}

void VoiceToInstrumentProcessor::cancelJobsForTrack(size_t trackIndex)
{
    std::lock_guard<std::mutex> lock(queueMutex);
    jobQueue.erase(
        std::remove_if(jobQueue.begin(), jobQueue.end(),
                       [trackIndex](const Job& j) { return j.trackIndex == trackIndex; }),
        jobQueue.end());
}

void VoiceToInstrumentProcessor::cancelJobsForClip(uint64_t clipId)
{
    if (clipId == 0) return;
    std::lock_guard<std::mutex> lock(queueMutex);
    jobQueue.erase(
        std::remove_if(jobQueue.begin(), jobQueue.end(),
                       [clipId](const Job& j) { return j.clipId == clipId; }),
        jobQueue.end());
}

void VoiceToInstrumentProcessor::cancelAll()
{
    std::lock_guard<std::mutex> lock(queueMutex);
    jobQueue.clear();
}

bool VoiceToInstrumentProcessor::hasJobForClip(uint64_t clipId) const
{
    if (clipId == 0) return false;
    std::lock_guard<std::mutex> lock(queueMutex);
    if (currentJobClipId.load() == clipId) return true;   // in-flight right now
    for (const auto& j : jobQueue)
        if (j.clipId == clipId) return true;              // still queued
    return false;
}

void VoiceToInstrumentProcessor::requestShutdown()
{
    cancelAll();
    signalThreadShouldExit();
    // Interrupt an in-flight persistent-worker job immediately (the worker thread's
    // read poll then sees EOF); the owning thread reaps the child later. Without
    // this, shutdown would wait for the current Python job to finish.
  #if !defined(_WIN32)
    if (const int p = workerPid.load(); p > 0) ::kill(static_cast<pid_t>(p), SIGKILL);
  #endif
    jobAvailable.signal();
}

void VoiceToInstrumentProcessor::run()
{
    while (!threadShouldExit()) {
        jobAvailable.wait(-1);

        if (threadShouldExit())
            break;

        // Process all available jobs
        while (!threadShouldExit()) {
            Job currentJob;
            {
                std::lock_guard<std::mutex> lock(queueMutex);
                if (jobQueue.empty()) {
                    currentJobClipId = 0;   // queue drained: nothing in flight
                    break;
                }
                // Prefer the first USER (non-low-priority) job so a background preview-bank render
                // never delays a real clip conversion / note-edit render. Fall back to FIFO order.
                size_t pick = 0;
                for (size_t i = 0; i < jobQueue.size(); ++i) {
                    if (!jobQueue[i].lowPriority) { pick = i; break; }
                }
                currentJob = std::move(jobQueue[pick]);
                jobQueue.erase(jobQueue.begin() + pick);
                // Mark in-flight BEFORE releasing the lock so hasJobForClip() sees an
                // unbroken queued->processing handoff (no window where the job vanishes).
                currentJobClipId = currentJob.clipId;
            }

            std::vector<float> resultData;
            std::string errorMessage;
            std::vector<NoteData> resultNotes;
            bool success = processOneJob(currentJob, resultData, errorMessage, resultNotes);

            // Post result to message thread - use clipId so the consumer can
            // resolve the (possibly-moved) clip's current position.
            auto cid = currentJob.clipId;
            auto instr = currentJob.instrument;
            auto kroot = currentJob.keyRoot;
            auto scl = currentJob.scale;
            const bool detectOnly = currentJob.detectOnly;
            const bool fromNotesRender = !currentJob.notesOverride.empty();

            if (success) {
                juce::MessageManager::callAsync([this, cid, instr, kroot, scl, detectOnly,
                                                  fromNotesRender, data = std::move(resultData),
                                                  notes = std::move(resultNotes)]() mutable {
                    if (onJobComplete)
                        onJobComplete(cid, std::move(data), "", instr, kroot, scl, std::move(notes),
                                      detectOnly, fromNotesRender);
                });
            } else {
                juce::MessageManager::callAsync([this, cid, instr, kroot, scl, detectOnly,
                                                  fromNotesRender, err = std::move(errorMessage)]() {
                    if (onJobComplete)
                        onJobComplete(cid, {}, err, instr, kroot, scl, {}, detectOnly, fromNotesRender);
                });
            }

            // Result dispatched: this job is no longer in flight. If the next loop pops
            // another job it re-sets this under the lock above; if the queue is now empty
            // it stays 0. Either way hasJobForClip() reports the truth from here on.
            currentJobClipId = 0;
        }
    }
}

VoiceToInstrumentProcessor::WorkerRun
VoiceToInstrumentProcessor::runJobViaWorker(const juce::StringArray& args,
                                            int& exitCode, juce::String& stdoutStr)
{
    auto dropWorker = [this]() {
        workerPid.store(0);
        if (worker) { worker->kill(); worker.reset(); }
    };
    auto failWorker = [this, &dropWorker](const char* why) {
        juce::Logger::writeToLog(juce::String("[ConvDiag] persistent worker failed (") + why +
                                 "), falling back to one-shot spawn"
                                 " (failures=" + juce::String(workerFailures + 1) + ")");
        dropWorker();
        ++workerFailures;
    };

    // Lazy spawn + wait for @@READY@@ (the one-time import cost lands here).
    if (!worker) {
        auto w = std::make_unique<PersistentPyWorker>();
        const juce::File logFile("/tmp/sonora_v2i_worker.log");
        juce::Logger::writeToLog("[ConvDiag] spawning persistent worker: " +
                                 pythonExecutable.getFullPathName() + " " +
                                 workerScript.getFullPathName());
        if (!w->spawn(pythonExecutable, workerScript, logFile)) {
            failWorker("spawn");
            return WorkerRun::Fallback;
        }
        for (;;) {
            std::string line;
            const auto st = w->readLine(line, 60000, [this] { return threadShouldExit(); });
            if (st == PersistentPyWorker::ReadStatus::Aborted)
                return WorkerRun::Aborted;  // shutdown; w's dtor kills+reaps the child
            if (st != PersistentPyWorker::ReadStatus::Line) {
                worker = std::move(w);
                failWorker(st == PersistentPyWorker::ReadStatus::Timeout ? "ready-timeout" : "ready-eof");
                return WorkerRun::Fallback;
            }
            if (line.rfind("@@READY@@", 0) == 0) break;
        }
        worker = std::move(w);
        workerPid.store(static_cast<int>(worker->pid));
        juce::Logger::writeToLog("[ConvDiag] persistent worker ready, pid=" +
                                 juce::String(static_cast<int>(worker->pid)));
    }

    // Request = the exact cli argv minus the "python script" prefix; JSON handles
    // the path escaping. The temp-file handoff is identical to the one-shot path.
    juce::Array<juce::var> argvArr;
    for (int i = 2; i < args.size(); ++i) argvArr.add(juce::var(args[i]));
    auto* obj = new juce::DynamicObject();
    const int rid = nextWorkerRequestId++;
    obj->setProperty("id", rid);
    obj->setProperty("argv", juce::var(argvArr));
    const std::string request = juce::JSON::toString(juce::var(obj), true).toStdString();

    if (!worker->sendLine(request)) {
        failWorker("write");
        return WorkerRun::Fallback;
    }

    for (;;) {
        std::string line;
        const auto st = worker->readLine(line, 120000, [this] { return threadShouldExit(); });
        if (st == PersistentPyWorker::ReadStatus::Aborted
            || st == PersistentPyWorker::ReadStatus::Timeout) {
            // Mirror the one-shot kill semantics: the job fails, nothing is retried.
            dropWorker();
            return WorkerRun::Aborted;
        }
        if (st == PersistentPyWorker::ReadStatus::Eof) {
            // EOF because requestShutdown SIGKILLed the child: abort the job cleanly
            // instead of counting a failure and spawning a doomed one-shot fallback.
            if (threadShouldExit()) {
                dropWorker();
                return WorkerRun::Aborted;
            }
            // Worker died mid-job (crash/OOM). Falling back re-runs this job from its
            // still-present temp inputs — idempotent, same outputs.
            failWorker("eof");
            return WorkerRun::Fallback;
        }
        if (line.rfind("@@RESULT@@", 0) == 0) {
            const juce::String payload = juce::String(line.substr(10)).trim();
            const juce::var parsed = juce::JSON::parse(payload);
            if (!parsed.isObject() || static_cast<int>(parsed.getProperty("id", -1)) != rid) {
                failWorker("bad-result");
                return WorkerRun::Fallback;
            }
            stdoutStr = payload;  // same JSON shape cli_convert prints (status/message/…)
            exitCode = (parsed.getProperty("status", juce::var()).toString() == "ok") ? 0 : 1;
            workerFailures = 0;   // healthy round-trip resets the failure budget
            return WorkerRun::Ok;
        }
        // Anything else on stdout is unexpected chatter — ignore and keep reading.
    }
}
