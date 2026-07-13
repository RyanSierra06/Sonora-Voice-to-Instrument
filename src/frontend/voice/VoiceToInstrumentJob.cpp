#include "voice/VoiceToInstrument.h"
#include <cstdlib>
#include <cerrno>
#include "voice/PersistentPyWorker.h"

bool VoiceToInstrumentProcessor::processOneJob(const Job& job,
                                                std::vector<float>& outData,
                                                std::string& outError,
                                                std::vector<NoteData>& outNotes)
{
    juce::Logger::writeToLog("[ConvDiag] processOneJob clipId=" + juce::String((juce::int64)job.clipId) +
                             " instrument='" + juce::String(job.instrument) + "'" +
                             " voiceData.size=" + juce::String((int)job.voiceData.size()));

    if (job.voiceData.empty()) {
        outError = "Empty audio data";
        return false;
    }

    // Normalize the voice audio before sending to the pitch-detection pipeline.
    // Many built-in mics capture vocals at very low levels (peak < 0.1), which
    // sits under the pipeline's per-frame energy gate (RMS > 0.02) and causes
    // soft singing to be rejected as silence. We target peak ~= 0.85 here so
    // soft and loud takes alike give the detector a strong, headroom-safe
    // signal. The user's stored clip data is unchanged - this only touches
    // the copy passed to Python.
    std::vector<float> normalized = job.voiceData;
    {
        float peak = 0.0f;
        for (float s : normalized) {
            const float a = std::abs(s);
            if (a > peak) peak = a;
        }

        // Skip normalisation if the recording is essentially silence; the
        // pipeline will (correctly) report no notes detected and we don't
        // want to amplify pure noise to a deafening level.
        constexpr float kSilenceFloor = 1.0e-4f;
        if (peak > kSilenceFloor) {
            constexpr float kTargetPeak = 0.85f;
            const float gain = kTargetPeak / peak;
            for (float& s : normalized) {
                s *= gain;
                if (s > 1.0f) s = 1.0f;
                else if (s < -1.0f) s = -1.0f;
            }
            juce::Logger::writeToLog("[ConvDiag] normalized: orig peak=" + juce::String(peak, 4) +
                                     " gain=" + juce::String(gain, 2) +
                                     " new peak=" + juce::String(kTargetPeak, 4));
        } else {
            juce::Logger::writeToLog("[ConvDiag] skipping normalisation: peak=" +
                                     juce::String(peak, 6) + " is below silence floor");
        }
    }

    // Create temp files. notesOutFile receives the detected/used note list back
    // from the pipeline; notesInFile carries an explicit edited note list in.
    juce::File inputFile = juce::File::createTempFile(".wav");
    juce::File outputFile = juce::File::createTempFile(".wav");
    juce::File notesOutFile = juce::File::createTempFile(".notes.json");
    juce::File notesInFile;  // only created for an explicit-notes render

    auto cleanupTemps = [&]() {
        inputFile.deleteFile();
        outputFile.deleteFile();
        notesOutFile.deleteFile();
        if (notesInFile != juce::File{}) notesInFile.deleteFile();
    };

    // Write *normalized* voice data to input WAV
    if (!writeWav(inputFile, normalized, job.sampleRate)) {
        outError = "Failed to write temp WAV file";
        cleanupTemps();
        return false;
    }

    // For an explicit-notes render, serialize the notes to JSON (seconds + MIDI).
    if (!job.notesOverride.empty()) {
        juce::Array<juce::var> arr;
        for (const auto& n : job.notesOverride) {
            auto* obj = new juce::DynamicObject();
            obj->setProperty("start", n.start);
            obj->setProperty("end", n.end);
            obj->setProperty("pitch", n.pitch);
            obj->setProperty("velocity", n.velocity);
            obj->setProperty("raw", n.raw);
            arr.add(juce::var(obj));
        }
        notesInFile = juce::File::createTempFile(".notes.json");
        if (!notesInFile.replaceWithText(juce::JSON::toString(juce::var(arr)))) {
            outError = "Failed to write notes input file";
            cleanupTemps();
            return false;
        }
    }

    // Build command
    juce::StringArray args;
    args.add(pythonExecutable.getFullPathName());
    args.add(cliScript.getFullPathName());
    args.add("--input");
    args.add(inputFile.getFullPathName());
    args.add("--notes-out");
    args.add(notesOutFile.getFullPathName());

    if (job.detectOnly) {
        // Detection only — no synthesis, no --output required. Pass the instrument +
        // key so the rendered pitch reported back matches what the clip plays.
        args.add("--detect-only");
        if (!job.instrument.empty()) {
            args.add("--instrument");
            args.add(juce::String(job.instrument));
        }
        if (job.keyRoot >= 0) {
            args.add("--key");
            args.add(juce::String(job.keyRoot));
            args.add("--scale");
            args.add(juce::String(job.scale));
        }
    } else {
        args.add("--output");
        args.add(outputFile.getFullPathName());
        args.add("--instrument");
        args.add(juce::String(job.instrument));

        if (!job.notesOverride.empty()) {
            // Render directly from the edited notes; pitches are authoritative so
            // no --key/--scale snapping is applied.
            args.add("--notes-in");
            args.add(notesInFile.getFullPathName());
        } else if (job.keyRoot >= 0) {
            // Overall-key auto-tune (only when a project key is set). The root
            // pitch class + scale are captured from the project at queue time.
            args.add("--key");
            args.add(juce::String(job.keyRoot));
            args.add("--scale");
            args.add(juce::String(job.scale));
        }
    }

    juce::Logger::writeToLog("[ConvDiag] processOneJob spawning: " + args.joinIntoString(" "));

    int exitCode = -1;
    juce::String stdoutStr;
    bool ranViaWorker = false;

    // Preferred path: the persistent warm worker (imports + models already loaded).
    // Any worker failure falls back to the one-shot spawn below for THIS SAME job;
    // two consecutive failures disable the worker path for the session.
    if (persistentEnabled && workerFailures < 2 && !threadShouldExit()) {
        switch (runJobViaWorker(args, exitCode, stdoutStr)) {
            case WorkerRun::Ok:
                ranViaWorker = true;
                break;
            case WorkerRun::Aborted:
                // Same semantics as the one-shot kill on shutdown/timeout.
                outError = "Processing cancelled or timed out";
                cleanupTemps();
                return false;
            case WorkerRun::Fallback:
                break;
        }
    }

    if (!ranViaWorker) {
        // One-shot spawn (original path; also the safety net when the worker fails).
        juce::ChildProcess process;
        if (!process.start(args)) {
            outError = "Failed to start Python process";
            cleanupTemps();
            return false;
        }

        // Wait for completion, polling so app shutdown (signalThreadShouldExit) can
        // interrupt promptly instead of blocking on the full 120s timeout. Killing
        // happens on this same worker thread, so there's no cross-thread race.
        {
            const juce::uint32 startMs = juce::Time::getMillisecondCounter();
            bool aborted = false;
            while (process.isRunning()) {
                if (threadShouldExit()) { aborted = true; break; }
                if (juce::Time::getMillisecondCounter() - startMs > 120000u) { aborted = true; break; }
                juce::Thread::sleep(20);
            }
            if (aborted) {
                process.kill();
                outError = "Processing cancelled or timed out";
                cleanupTemps();
                return false;
            }
        }

        exitCode = process.getExitCode();
        stdoutStr = process.readAllProcessOutput();
    }

    juce::Logger::writeToLog("[ConvDiag] processOneJob exitCode=" + juce::String(exitCode) +
                             " stdout(<=500ch)='" +
                             stdoutStr.substring(0, 500) + "'");

    // For diagnostics: preserve a copy of the input WAV in a temp dir so we can
    // inspect it post-mortem. Overwrite each conversion so it doesn't fill up.
  #if defined(_WIN32)
    juce::File preserved = juce::File::getSpecialLocation(juce::File::tempDirectory)
                               .getChildFile("sonora_last_input.wav");
  #else
    juce::File preserved("/tmp/sonora_last_input.wav");
  #endif
    preserved.deleteFile();
    inputFile.copyFileTo(preserved);
    juce::Logger::writeToLog("[ConvDiag] preserved input WAV to " + preserved.getFullPathName());

    // Clean up input file
    inputFile.deleteFile();

    if (exitCode != 0) {
        // Try to parse error from JSON output
        juce::var jsonResult = juce::JSON::parse(stdoutStr);
        if (jsonResult.isObject() && jsonResult.hasProperty("message")) {
            outError = jsonResult["message"].toString().toStdString();
        } else {
            outError = "Pipeline failed with exit code " + std::to_string(exitCode);
        }
        outputFile.deleteFile();
        notesOutFile.deleteFile();
        if (notesInFile != juce::File{}) notesInFile.deleteFile();
        return false;
    }

    // Parse the detected/used note list (seconds + MIDI) from the sidecar JSON.
    // Best-effort: a missing/garbled file just yields no notes, never an error.
    outNotes.clear();
    if (notesOutFile.existsAsFile()) {
        juce::var parsed = juce::JSON::parse(notesOutFile);
        if (auto* a = parsed.getArray()) {
            outNotes.reserve(static_cast<size_t>(a->size()));
            for (auto& v : *a) {
                NoteData nd;
                nd.start = static_cast<double>(v.getProperty("start", 0.0));
                nd.end = static_cast<double>(v.getProperty("end", 0.0));
                nd.pitch = static_cast<int>(v.getProperty("pitch", 60));
                nd.velocity = static_cast<int>(v.getProperty("velocity", 90));
                nd.raw = static_cast<int>(v.getProperty("raw", nd.pitch));
                outNotes.push_back(nd);
            }
        }
    }
    notesOutFile.deleteFile();
    if (notesInFile != juce::File{}) notesInFile.deleteFile();

    // Detect-only: no audio rendered — return the notes and stop here.
    if (job.detectOnly) {
        outputFile.deleteFile();
        return true;
    }

    // Read the output WAV
    if (!outputFile.existsAsFile()) {
        outError = "Output WAV file not created";
        return false;
    }

    if (!readWav(outputFile, outData)) {
        outError = "Failed to read output WAV file";
        outputFile.deleteFile();
        return false;
    }

    // Clean up output file
    outputFile.deleteFile();

    // Normalize the rendered instrument audio to a single, consistent loudness so
    // every translated clip plays at the same level regardless of the source clip's
    // loudness, the derived MIDI velocities, or the SoundFont. Without this the
    // synth output is quiet and clip-dependent, so clips "only get loud at 200%".
    // We loudness-match on RMS (perceived loudness) with a peak ceiling for
    // headroom, mirroring the input normalisation above and _normalize_loudness in
    // the Python pitch detector. This is the single chokepoint all converted audio
    // (melodic, chord, drum; any instrument/SoundFont) passes through.
    {
        float peak = 0.0f;
        for (float s : outData) {
            const float a = std::abs(s);
            if (a > peak) peak = a;
        }

        // Skip silent / failed conversions - never amplify silence or noise.
        constexpr float kOutputSilenceFloor = 1.0e-3f;
        if (peak > kOutputSilenceFloor) {
            // RMS over "active" samples only, so rest-heavy clips aren't
            // over-amplified by long near-silent stretches.
            const float activeFloor = (peak * 0.05f > 1.0e-4f) ? peak * 0.05f : 1.0e-4f;
            double sumSq = 0.0;
            size_t activeCount = 0;
            for (float s : outData) {
                if (std::abs(s) > activeFloor) {
                    sumSq += static_cast<double>(s) * static_cast<double>(s);
                    ++activeCount;
                }
            }
            const float rms = (activeCount > 0)
                ? static_cast<float>(std::sqrt(sumSq / static_cast<double>(activeCount)))
                : 0.0f;

            // Target ~-14 dBFS RMS (10^(-14/20) ~= 0.1995): a comfortable, strong
            // "100% = normal" level with headroom so a 200% track boost is audibly
            // louder before the playback soft-clip engages. Peak ceiling keeps a
            // little headroom; max-gain cap stops genuinely quiet-but-not-silent
            // clips from being blown up into noise.
            constexpr float kOutputTargetRms = 0.1995f;   // -14 dBFS
            constexpr float kOutputPeakCeiling = 0.9f;
            constexpr float kOutputMaxGain = 20.0f;

            if (rms > 0.0f) {
                float gain = kOutputTargetRms / rms;
                if (gain * peak > kOutputPeakCeiling) gain = kOutputPeakCeiling / peak;
                if (gain > kOutputMaxGain) gain = kOutputMaxGain;
                for (float& s : outData) s *= gain;

                juce::Logger::writeToLog("[ConvDiag] output normalized: peak=" + juce::String(peak, 4) +
                                         " rms=" + juce::String(rms, 4) +
                                         " gain=" + juce::String(gain, 3));
            }
        } else {
            juce::Logger::writeToLog("[ConvDiag] skipping output normalisation: peak=" +
                                     juce::String(peak, 6) + " is below silence floor");
        }
    }

    // Handle length mismatch: pad or truncate to match original
    size_t originalLength = job.voiceData.size();
    if (outData.size() < originalLength) {
        outData.resize(originalLength, 0.0f);  // Zero-pad
    } else if (outData.size() > originalLength) {
        outData.resize(originalLength);  // Truncate
    }

    return true;
}

bool VoiceToInstrumentProcessor::writeWav(const juce::File& file,
                                           const std::vector<float>& data,
                                           int sampleRate)
{
    juce::WavAudioFormat wavFormat;
    std::unique_ptr<juce::OutputStream> outputStream = std::make_unique<juce::FileOutputStream>(file);

    if (dynamic_cast<juce::FileOutputStream*>(outputStream.get())->failedToOpen())
        return false;

    auto options = juce::AudioFormatWriterOptions()
        .withSampleRate(static_cast<double>(sampleRate))
        .withNumChannels(1)
        .withBitsPerSample(16);

    auto writer = wavFormat.createWriterFor(outputStream, options);

    if (!writer)
        return false;

    // Write data
    juce::AudioBuffer<float> buffer(1, static_cast<int>(data.size()));
    buffer.copyFrom(0, 0, data.data(), static_cast<int>(data.size()));

    return writer->writeFromAudioSampleBuffer(buffer, 0, static_cast<int>(data.size()));
}

bool VoiceToInstrumentProcessor::readWav(const juce::File& file,
                                          std::vector<float>& outData)
{
    std::unique_ptr<juce::AudioFormatReader> reader(formatManager.createReaderFor(file));

    if (!reader)
        return false;

    int numSamples = static_cast<int>(reader->lengthInSamples);
    if (numSamples <= 0)
        return false;

    juce::AudioBuffer<float> buffer(static_cast<int>(reader->numChannels), numSamples);
    reader->read(&buffer, 0, numSamples, 0, true, true);

    // Convert to mono if needed
    outData.resize(numSamples);
    if (reader->numChannels == 1) {
        const float* src = buffer.getReadPointer(0);
        std::copy(src, src + numSamples, outData.begin());
    } else {
        // Mix to mono
        const float* left = buffer.getReadPointer(0);
        const float* right = buffer.getReadPointer(1);
        for (int i = 0; i < numSamples; i++) {
            outData[i] = (left[i] + right[i]) * 0.5f;
        }
    }

    // Resample if needed (target is 44100 Hz)
    if (reader->sampleRate != 44100.0 && reader->sampleRate > 0) {
        double ratio = 44100.0 / reader->sampleRate;
        size_t newLength = static_cast<size_t>(outData.size() * ratio);
        std::vector<float> resampled(newLength);

        for (size_t i = 0; i < newLength; i++) {
            double srcPos = i / ratio;
            size_t srcIdx = static_cast<size_t>(srcPos);
            if (srcIdx < outData.size() - 1) {
                float frac = static_cast<float>(srcPos - srcIdx);
                resampled[i] = outData[srcIdx] * (1.0f - frac) + outData[srcIdx + 1] * frac;
            } else if (srcIdx < outData.size()) {
                resampled[i] = outData[srcIdx];
            }
        }
        outData = std::move(resampled);
    }

    return true;
}
