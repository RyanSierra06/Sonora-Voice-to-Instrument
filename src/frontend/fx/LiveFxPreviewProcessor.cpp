#include "fx/LiveFxPreviewProcessor.h"
#include "fx/CppFxChain.h"   // shared C++ effect engine (same one the commit uses)

#include <juce_audio_basics/juce_audio_basics.h>
#include <algorithm>

LiveFxPreviewProcessor::LiveFxPreviewProcessor()
    : juce::Thread("LiveFxPreview")
{
    // High priority (performance cores + higher clocks): the preview render must land
    // as fast as possible so the waveform tracks the slider with no perceptible lag,
    // even while the message thread is busy handling the drag. Playback runs on a
    // separate PortAudio realtime thread, so this doesn't compete with it; `high`
    // (not `highest`) keeps it from contending with the UI.
    startThread(juce::Thread::Priority::high);
}

LiveFxPreviewProcessor::~LiveFxPreviewProcessor()
{
    signalThreadShouldExit();
    jobAvailable.signal();
    stopThread(2000);
}

void LiveFxPreviewProcessor::queuePreview(Job job)
{
    {
        std::lock_guard<std::mutex> lock(jobMutex);
        pendingJob = std::move(job);   // single-slot: newest params win
        hasPending = true;
    }
    jobAvailable.signal();
}

void LiveFxPreviewProcessor::cancel()
{
    std::lock_guard<std::mutex> lock(jobMutex);
    hasPending = false;
    pendingJob = Job{};
}

void LiveFxPreviewProcessor::requestShutdown()
{
    cancel();
    signalThreadShouldExit();
    jobAvailable.signal();
}

void LiveFxPreviewProcessor::run()
{
    while (!threadShouldExit()) {
        jobAvailable.wait(-1);
        if (threadShouldExit()) break;

        for (;;) {
            Job job;
            {
                std::lock_guard<std::mutex> lock(jobMutex);
                if (!hasPending) break;
                job = std::move(pendingJob);
                hasPending = false;
            }
            if (threadShouldExit()) break;

            StereoBuffer result;
            renderJob(job, result);

            juce::MessageManager::callAsync(
                [this, cid = job.clipId, key = job.previewKey, tIdx = job.trackIdx,
                 cIdx = job.clipIdx, data = std::move(result)]() mutable {
                    if (onPreviewComplete) onPreviewComplete(cid, key, std::move(data), tIdx, cIdx);
                });
        }
    }
}

void LiveFxPreviewProcessor::renderJob(const Job& job, StereoBuffer& out)
{
    out = {};  // empty == nothing previewable
    if (!job.dryData || job.dryData->empty()) return;
    const std::vector<float>& dry = *job.dryData;
    const int n = static_cast<int>(dry.size());

    // Parse the chain: keep the previewable effects (in order), the type signature,
    // and the total DSP cost weight.
    juce::var parsed = juce::JSON::parse(juce::String(job.effectsJson));
    if (!parsed.isArray()) return;

    std::vector<juce::var> objs;        // previewable effect JSON objects, in order
    juce::String sig;
    int totalWeight = 0;
    for (const auto& el : *parsed.getArray()) {
        if (!el.isObject()) continue;
        const juce::String type = el["type"].toString();
        if (cppfx::createFxEffect(type) == nullptr) continue;  // skip non-C++ effects
        objs.push_back(el);
        sig << type << "|";
        // DISPLAY weights (heavier reverb/pitch) so the preview decimates them more and
        // stays snappy — and matches renderDisplayMono exactly (same F => no shift).
        totalWeight += cppfx::effectDisplayCostWeight(type);
    }
    if (objs.empty()) return;  // no C++-renderable effect active -> no live preview
    if (totalWeight < 1) totalWeight = 1;

    // The DISPLAY budget (kPreviewBudget) for every preview frame. The committed
    // fxDisplay renders through the SAME budget (cppfx::renderDisplayMono), so the
    // on-screen shape is byte-identical from drag → release → reopen (no shift). It is
    // lighter than the AUDIO budget (kWeightedBudget, used only for the played/baked
    // fxLeft/fxRight) so heavy STACKS stay instant while the audio stays full quality.
    // (job.fullQuality is still honoured upstream as a rate-gate-bypass hint; it does
    // not select a budget here.)
    const int F = cppfx::decimationFactor(n, totalWeight, cppfx::kPreviewBudget);
    const double previewSR = static_cast<double>(job.sampleRate) / F;
    sig << "F" << F;                // re-prepare the chain if the decimation (=> SR) changes

    // Rebuild the prepared chain only when the SET of effects (or the SR) changed;
    // otherwise reuse the prepared instances and just push the new params (cheap).
    if (sig != chainSignature || previewChain.size() != objs.size()) {
        previewChain.clear();
        for (const auto& el : objs) {
            auto fx = cppfx::createFxEffect(el["type"].toString());
            if (fx) {
                fx->prepare(previewSR, cppfx::kBlockSize);
                previewChain.push_back(std::move(fx));
            }
        }
        chainSignature = sig;
    }
    if (previewChain.size() != objs.size()) { previewChain.clear(); chainSignature = {}; return; }

    for (size_t i = 0; i < previewChain.size(); ++i)
        cppfx::configureFxEffect(*previewChain[i], objs[i], previewSR);

    // Decimated dry cached by source identity + F (same box-average the commit uses):
    // recomputed only when the dry snapshot or decimation changes, so a continuous
    // drag pays the O(n) average once, not per tick. F=1 (the normal case) is a copy.
    if (cachedDryPtr != job.dryData || cachedDecF != F) {
        cachedDecimated = cppfx::decimate(dry, F);
        cachedDryPtr = job.dryData;
        cachedDecF = F;
    }

    // Shared render core (latency-trim + upsample + mono->stereo), reusing workBuf.
    out = cppfx::processChain(previewChain, cachedDecimated, F, n, workBuf);
}
