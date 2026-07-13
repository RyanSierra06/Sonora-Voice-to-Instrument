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

void MainComponent::requestClipEffectRender(size_t trackIndex, int clipIndex) {
    if (!effectProcessor) return;
    if (trackIndex >= tracks.size() || clipIndex < 0 ||
        clipIndex >= static_cast<int>(tracks[trackIndex].clips.size())) {
        return;
    }
    auto& clip = tracks[trackIndex].clips[clipIndex];

    if (!clip.hasActiveEffects()) {
        // Nothing dialed in: drop any pending render and stored wet so the clip
        // plays dry.
        juce::Logger::writeToLog("[FXDiag] requestRender clip=" + juce::String((juce::int64)clip.clipId) +
                                 " SKIP no-active-effects; cleared wet");
        effectProcessor->cancelJobsForClip(clip.clipId);
        clip.clearFx();
        clip.clearFxSrc();
        // No HQ render will fire (and thus none will clear the preview), so drop
        // any live preview here — otherwise dialing all effects to off would leave
        // a stale preview shape/sound on the clip.
        clip.clearFxPreview();
        return;
    }

    // FULL-TAKE path (normal speed, has an original to extend into, NOT normalized): render
    // the effect chain over the WHOLE base take and window it, so trim/extend/cut re-window
    // the wet with NO re-render. For an untrimmed clip the take IS the window, so this matches
    // the old per-window render byte-for-byte. Normalize bakes loudness into the WINDOW
    // (clip.data) only — not the take — so a normalized clip uses the window path below.
    if (clip.isSpeedNormal() && clip.hasOriginalState() && !clip.normalizeRequested) {
        const std::vector<float>& full = clipExtendableSource(clip, trackIndex);
        if (!full.empty()) {
            if (clip.fxSrcValidFor(full)) {
                if (clip.fxCurrent()) return;  // cache present AND window already synced
                if (clip.windowFxFromSrc(clip.dataSrcOffset, static_cast<int>(clip.data.size())))
                    return;                    // re-windowed from cache, no render
            }
            // Untrimmed clip whose window wet is current: the window wet IS the whole take,
            // so adopt it as the full-take cache with NO render. Keeps load fast (don't
            // re-render every effected clip just to populate the cache) while making a
            // later trim+extend re-window with no re-render.
            const bool untrimmed = (clip.dataSrcOffset == 0 && clip.data.size() == full.size());
            if (untrimmed && clip.fxCurrent()) {
                clip.fxSrcLeft    = clip.fxLeft;
                clip.fxSrcRight   = clip.fxRight;
                clip.fxSrcDisplay = clip.fxDisplay;
                clip.fxSrcKey     = clip.fxKey(AudioClip::fingerprintOf(full));
                return;
            }
            // Cache missing/stale -> render the full take (even if the window wet is
            // currently valid, e.g. a loaded trimmed clip) so the clip becomes extend-ready.
            EffectRenderProcessor::Job job;
            job.clipId      = clip.clipId;
            job.fxKey       = clip.fxKey(AudioClip::fingerprintOf(full));  // full-take identity
            job.dryData     = full;
            job.effectsJson = clip.effectsJson().toStdString();
            job.sampleRate  = 44100;
            job.fullSource  = true;
            job.fullFp      = AudioClip::fingerprintOf(full);
            juce::Logger::writeToLog("[FXDiag] requestRender clip=" + juce::String((juce::int64)clip.clipId) +
                                     " QUEUE full-take src=" + juce::String((int)full.size()));
            effectProcessor->queueJob(std::move(job));
            return;
        }
        // full empty -> fall through to the window path
    }

    // WINDOW path (stretched, or no original): render on the post-stretch playback buffer.
    // No full-take cache in this mode (extend falls back to re-render).
    clip.clearFxSrc();
    if (clip.fxCurrent()) {
        return;  // wet already matches the current params/audio
    }
    const std::vector<float>& dry = clip.getPlaybackData();
    if (dry.empty()) {
        return;
    }
    EffectRenderProcessor::Job job;
    job.clipId      = clip.clipId;
    job.fxKey       = clip.fxKey();
    job.dryData     = dry;                        // mono dry, post-stretch (the clip's top layer)
    job.effectsJson = clip.effectsJson().toStdString();
    job.sampleRate  = 44100;
    job.fullSource  = false;
    juce::Logger::writeToLog("[FXDiag] requestRender clip=" + juce::String((juce::int64)clip.clipId) +
                             " QUEUE window fxKey=" + juce::String((juce::int64)job.fxKey) +
                             " dry=" + juce::String((int)job.dryData.size()));
    effectProcessor->queueJob(std::move(job));
}

// Call right after a key/scale change swaps clip.data (re-conversion or a cache
// hit). Restores the clip's persistent post-processing: re-bake the loudness
// normalize if the user had it on (it can't survive a data swap), then the FX wet
// re-renders on top. normalizeClip() -> onNormalizeComplete -> requestClipEffectRender,
// so the FX chain re-renders after the bake. When no normalize is wanted this is
// just requestClipEffectRender() (today's behavior).
void MainComponent::reapplyClipNormalizeAndEffects(size_t trackIndex, int clipIndex) {
    if (trackIndex >= tracks.size() || clipIndex < 0 ||
        clipIndex >= static_cast<int>(tracks[trackIndex].clips.size())) {
        return;
    }
    auto& clip = tracks[trackIndex].clips[clipIndex];
    // canUnNormalize()==false here means the new data is NOT yet normalized, so
    // normalizeClip() takes its "measure & bake" path (NOT the revert/toggle path).
    // Guarding on it is essential: if data were already normalized, normalizeClip
    // would toggle the normalize back OFF.
    if (clip.normalizeRequested && !clip.canUnNormalize() && !clip.data.empty())
        normalizeClip(trackIndex, clipIndex);
    else
        requestClipEffectRender(trackIndex, clipIndex);
}

// Re-validate a freshly-placed clip's data-keyed caches after a copy/paste/duplicate/move.
// The struct copy already carried the effect chain, tempo fields, and volume envelope; this
// rebuilds the two caches that are keyed to the dry audio and go stale when a placement path
// swaps clip.data (revert-to-voice / promote-a-cached-conversion): the HQ time-stretch and the
// wet FX render. Both sub-calls are no-ops when the copied caches already match the current
// data (a pure duplicate / same-instrument paste pays nothing). Skipped while an instrument
// conversion is in flight — that job's onJobComplete reapplies the same post-processing once
// the new audio lands.
void MainComponent::reapplyClipPostProcessing(size_t trackIndex, int clipIndex) {
    if (trackIndex >= tracks.size() || clipIndex < 0 ||
        clipIndex >= static_cast<int>(tracks[trackIndex].clips.size())) {
        return;
    }
    auto& clip = tracks[trackIndex].clips[clipIndex];
    const auto st = clip.instrumentProcessingState;
    if (st == AudioClip::InstrumentProcessingState::Queued ||
        st == AudioClip::InstrumentProcessingState::Processing) {
        return;  // conversion in flight; onJobComplete will reapply post-processing
    }
    juce::Logger::writeToLog("[FXDiag] reapplyPost clip=" + juce::String((juce::int64)clip.clipId) +
        " HQcurrent=" + juce::String((int)clip.isSpeedBufferHQCurrent()) +
        " fxCurrent=" + juce::String((int)clip.fxCurrent()) +
        " fxKey=" + juce::String((juce::int64)clip.fxKey()) +
        " renderedKey=" + juce::String((juce::int64)clip.fxRenderedKey));
    // Rebuild the stretch only if the copied buffer is stale for this data+speed. A
    // CONSISTENT cheap (non-HQ) slice is left alone on purpose: forcing the HQ upgrade
    // here would land seconds later, flip speedIsHQ -> new fxKey -> wet re-render, and
    // visibly reshape a just-split/pasted clip. The upgrade keeps its usual trigger
    // (warmStretchesForPlayback on play), same as the uncut original.
    if (!clip.isSpeedNormal() && !clip.isSpeedBufferCurrent()) {
        clip.invalidateSpeedBuffer();
        requestClipStretch(trackIndex, clipIndex);
    }
    // Re-bake normalize (if requested) then re-render the wet FX. No-op when fxCurrent().
    reapplyClipNormalizeAndEffects(trackIndex, clipIndex);
}

// FX clips (riser/impact/sweep) have no musical key, so the effects-panel "Key"
// dropdown TRANSPOSES them instead of running autotune-to-scale (which would
// corrupt a non-vocal sample). The transpose is implemented as a single managed
// PitchShiftEffect on the clip so it flows through the already-working pedalboard
// FX pipeline and is audible on Play.
void MainComponent::applyFxClipTranspose(size_t trackIndex, int clipIndex, int targetRoot) {
    if (trackIndex >= tracks.size() || clipIndex < 0 ||
        clipIndex >= static_cast<int>(tracks[trackIndex].clips.size())) {
        return;
    }
    auto& clip = tracks[trackIndex].clips[clipIndex];

    // Smallest semitone move that lands on the target pitch class, relative to the
    // clip's base key (range about -5..+6). "None" (targetRoot < 0) => no transpose.
    float semi = 0.0f;
    if (targetRoot >= 0) {
        int diff = ((targetRoot - clip.fxBaseKeyRoot) % 12 + 12) % 12;  // 0..11
        if (diff > 6) diff -= 12;                                       // wrap to -5..6
        semi = static_cast<float>(diff);
    }

    // Find-or-create a single PitchShiftEffect — UPDATE it, never stack new ones on
    // repeated key changes.
    PitchShiftEffect* ps = nullptr;
    for (auto& e : clip.effects) {
        if (auto* p = dynamic_cast<PitchShiftEffect*>(e.get())) { ps = p; break; }
    }
    if (!ps) {
        auto fresh = std::make_shared<PitchShiftEffect>();
        ps = fresh.get();
        clip.effects.push_back(std::move(fresh));
    }
    ps->semitones = semi;
    ps->enabled = ps->isActive();   // enabled only when there's a real (non-zero) shift
    ps->updateParameters();

    // Render through the working pedalboard pipeline (heard on Play). With a 0 shift
    // and nothing else active, requestClipEffectRender clears the wet so the clip
    // plays back at its original pitch.
    rebuildPlayerEffects(trackIndex, clipIndex);
}

void MainComponent::normalizeClip(size_t trackIndex, int clipIndex) {
    if (!effectProcessor) return;
    if (trackIndex >= tracks.size() || clipIndex < 0 ||
        clipIndex >= static_cast<int>(tracks[trackIndex].clips.size())) {
        return;
    }
    auto& clip = tracks[trackIndex].clips[clipIndex];
    if (clip.data.empty()) return;

    // Toggle: if already normalized this session, a second click reverts it by
    // restoring the stashed pre-normalize audio (no subprocess needed).
    if (clip.canUnNormalize()) {
        saveUndoState("Un-normalize clip");
        clip.data = std::move(clip.preNormalizeData);
        clip.preNormalizeData.clear();
        clip.normalizedDataFP = 0;
        clip.normalizeRequested = false;  // user turned it off: don't re-bake on future key changes
        clip.invalidateSpeedBuffer();
        clip.clearFx();
        if (trackIndex < trackLanes.size() && trackLanes[trackIndex]) {
            if (auto* w = trackLanes[trackIndex]->getWaveformComponent()) w->repaint();
        }
        requestClipEffectRender(trackIndex, clipIndex);
        if (playing || recording) refreshPlayerTrackInPlace(trackIndex);
        if (effectsPanel) effectsPanel->refreshNormalizeButton(clip.clipId);
        if (statusLabel) {
            statusLabel->setText("Normalize removed", juce::dontSendNotification);
            statusLabel->setColour(juce::Label::textColourId, getAccentColor());
        }
        juce::Logger::writeToLog("[FXDiag] un-normalize clip=" + juce::String((juce::int64)clip.clipId));
        return;
    }

    clip.normalizeRequested = true;  // remember the intent so key/scale changes re-bake it

    if (effectsPanel) effectsPanel->setNormalizePending(clip.clipId);  // button -> "Normalizing..."
    if (statusLabel) {
        statusLabel->setText("Normalizing...", juce::dontSendNotification);
        statusLabel->setColour(juce::Label::textColourId, getAccentColor());
    }

    EffectRenderProcessor::Job job;
    job.kind        = EffectRenderProcessor::Kind::Normalize;
    job.clipId      = clip.clipId;
    job.dryData     = clip.data;   // measure the clip's current (dry) audio
    job.sampleRate  = 44100;
    job.targetLufs  = -14.0;       // streaming-standard integrated loudness
    job.peakDb      = -1.0;        // true-peak ceiling so the boost can't clip
    juce::Logger::writeToLog("[FXDiag] normalizeClip QUEUE clip=" + juce::String((juce::int64)clip.clipId) +
                             " dry=" + juce::String((int)job.dryData.size()));
    effectProcessor->queueJob(std::move(job));
}

void MainComponent::runFxSelfTest() {
    if (std::getenv("SONORA_FXTEST") == nullptr) return;
    juce::Logger::writeToLog("[FXDiag] FXTEST starting");

    const int sr = 44100;
    const int n  = sr;  // 1 second

    TrackInfo track;
    track.name = "FXTEST";
    track.muted = false; track.solo = false; track.volume = 1.0f;
    track.color = juce::Colour(0xff888888);
    track.instrumentName = "FXTEST";

    AudioClip clip;
    clip.clipId = makeClipId();
    clip.startPosition = 0;
    clip.data.resize(static_cast<size_t>(n));
    for (int i = 0; i < n; ++i)
        clip.data[i] = 0.3f * std::sin(2.0 * juce::MathConstants<double>::pi * 220.0 * i / sr);
    clip.originalData = clip.data;

    auto pitch = std::make_shared<PitchShiftEffect>();
    pitch->semitones = 7.0f;
    pitch->updateParameters();
    pitch->enabled = true;
    clip.effects.push_back(pitch);

    track.clips.push_back(std::move(clip));
    tracks.push_back(std::move(track));
    const size_t idx = tracks.size() - 1;
    const uint64_t cid = tracks[idx].clips[0].clipId;

    juce::Logger::writeToLog("[FXDiag] FXTEST track=" + juce::String((int)idx) +
                             " clip=" + juce::String((juce::int64)cid) +
                             " hasActive=" + juce::String(tracks[idx].clips[0].hasActiveEffects() ? 1 : 0) +
                             " fxKey=" + juce::String((juce::int64)tracks[idx].clips[0].fxKey()));
    requestClipEffectRender(idx, 0);

    juce::Timer::callAfterDelay(5000, [this, cid]() {
        for (size_t t = 0; t < tracks.size(); ++t) {
            for (auto& c : tracks[t].clips) {
                if (c.clipId != cid) continue;
                const bool cur = c.fxCurrent();
                double maxd = 0.0, rmsWet = 0.0, rmsDry = 0.0;
                const size_t m = std::min(c.fxLeft.size(), c.data.size());
                for (size_t i = 0; i < m; ++i) {
                    maxd = std::max(maxd, (double)std::abs(c.fxLeft[i] - c.data[i]));
                    rmsWet += (double)c.fxLeft[i] * c.fxLeft[i];
                    rmsDry += (double)c.data[i] * c.data[i];
                }
                if (m) { rmsWet = std::sqrt(rmsWet / m); rmsDry = std::sqrt(rmsDry / m); }
                const bool pass = cur && c.fxLeft.size() == c.data.size() && maxd > 0.01;
                juce::Logger::writeToLog(juce::String("[FXDiag] FXTEST ") + (pass ? "PASS" : "FAIL") +
                    " fxCurrent=" + juce::String(cur ? 1 : 0) +
                    " wetLen=" + juce::String((int)c.fxLeft.size()) +
                    " dataLen=" + juce::String((int)c.data.size()) +
                    " maxDiff=" + juce::String(maxd, 4) +
                    " rmsDry=" + juce::String(rmsDry, 4) + " rmsWet=" + juce::String(rmsWet, 4));

                // Definitive end-to-end check: dump what the PLAYER would mix
                // (renderToBuffer uses the wet when fxCurrent) to a WAV for analysis.
                auto mix = tracks[t].renderToBuffer();
                juce::File outWav("/tmp/sonora_fxtest_render.wav");
                outWav.deleteFile();
                juce::WavAudioFormat wav;
                std::unique_ptr<juce::OutputStream> os = std::make_unique<juce::FileOutputStream>(outWav);
                auto opts = juce::AudioFormatWriterOptions()
                    .withSampleRate(44100.0).withNumChannels(1).withBitsPerSample(16);
                std::unique_ptr<juce::AudioFormatWriter> wr(wav.createWriterFor(os, opts));
                if (wr) {
                    juce::AudioBuffer<float> b(1, (int)mix.left.size());
                    b.copyFrom(0, 0, mix.left.data(), (int)mix.left.size());
                    wr->writeFromAudioSampleBuffer(b, 0, (int)mix.left.size());
                }
                juce::Logger::writeToLog("[FXDiag] FXTEST wrote player mix to /tmp/sonora_fxtest_render.wav len=" +
                                         juce::String((int)mix.left.size()));
                return;
            }
        }
        juce::Logger::writeToLog("[FXDiag] FXTEST FAIL clip vanished");
    });
}

// Detect the closest key of mono audio: FFT magnitude chroma + Krumhansl-Schmuckler
// profile correlation. Fast/synchronous (well under a frame even on long clips, since
// the hop is capped) so the suggestion is instant. Returns false if too short/silent.
static bool detectKeyChroma(const std::vector<float>& mono, double sr,
                            int& outRoot, juce::String& outScale) {
    constexpr int order = 12;
    constexpr int fftSize = 1 << order;  // 4096
    const int n = static_cast<int>(mono.size());
    if (n < fftSize || sr < 1000.0) return false;

    juce::dsp::FFT fft(order);
    std::vector<float> buf(static_cast<size_t>(fftSize) * 2, 0.0f);
    double chroma[12] = {0};

    // Cap to ~200 frames so even multi-minute clips analyze in a few ms.
    int hop = fftSize / 2;
    const int span = n - fftSize;
    const int maxFrames = 200;
    if (span / hop + 1 > maxFrames) hop = std::max(fftSize / 2, span / maxFrames);

    int frames = 0;
    for (int s = 0; s + fftSize <= n; s += hop) {
        for (int i = 0; i < fftSize; ++i) {
            const float w = 0.5f * (1.0f - std::cos(2.0f * juce::MathConstants<float>::pi * i / fftSize));
            buf[static_cast<size_t>(i)] = mono[static_cast<size_t>(s + i)] * w;
        }
        std::fill(buf.begin() + fftSize, buf.end(), 0.0f);
        fft.performRealOnlyForwardTransform(buf.data());
        for (int k = 1; k < fftSize / 2; ++k) {
            const double f = static_cast<double>(k) * sr / static_cast<double>(fftSize);
            if (f < 55.0 || f > 5000.0) continue;
            const double re = buf[static_cast<size_t>(2 * k)];
            const double im = buf[static_cast<size_t>(2 * k + 1)];
            const double mag = std::sqrt(re * re + im * im);
            const int midi = static_cast<int>(std::lround(12.0 * std::log2(f / 440.0) + 69.0));
            chroma[((midi % 12) + 12) % 12] += mag;
        }
        ++frames;
    }
    if (frames == 0) return false;
    double sum = 0.0; for (double v : chroma) sum += v;
    if (sum < 1e-9) return false;
    for (double& v : chroma) v /= sum;

    static const double MAJ[12] = {6.35,2.23,3.48,2.33,4.38,4.09,2.52,5.19,2.39,3.66,2.29,2.88};
    static const double MIN[12] = {6.33,2.68,3.52,5.38,2.60,3.53,2.54,4.75,3.98,2.69,3.34,3.17};
    auto corr = [&chroma](const double* prof, int root) -> double {
        double a[12];
        for (int i = 0; i < 12; ++i) a[i] = prof[(((i - root) % 12) + 12) % 12];
        double ma = 0, mc = 0;
        for (int i = 0; i < 12; ++i) { ma += a[i]; mc += chroma[i]; }
        ma /= 12.0; mc /= 12.0;
        double num = 0, da = 0, dc = 0;
        for (int i = 0; i < 12; ++i) { double x = a[i]-ma, y = chroma[i]-mc; num += x*y; da += x*x; dc += y*y; }
        const double den = std::sqrt(da * dc);
        return den > 1e-9 ? num / den : 0.0;
    };
    double best = -2.0; int bestRoot = 0; bool bestMajor = true;
    for (int root = 0; root < 12; ++root) {
        const double cM = corr(MAJ, root), cm = corr(MIN, root);
        if (cM > best) { best = cM; bestRoot = root; bestMajor = true; }
        if (cm > best) { best = cm; bestRoot = root; bestMajor = false; }
    }
    outRoot = bestRoot;
    outScale = bestMajor ? "major" : "minor";
    return true;
}

void MainComponent::requestKeySuggestion(size_t trackIndex, int clipIndex) {
    if (trackIndex >= tracks.size() || clipIndex < 0 ||
        clipIndex >= static_cast<int>(tracks[trackIndex].clips.size())) {
        return;
    }
    auto& clip = tracks[trackIndex].clips[clipIndex];

    // Analyze the clip's CURRENT heard audio: the stereo wet (mono-summed) when a
    // matching FX render exists at normal speed, otherwise the dry clip data. This
    // reflects instrument + effects + pitch + key — "how it sounds right now".
    std::vector<float> mono;
    if (clip.isSpeedNormal() && clip.fxCurrent()
        && !clip.fxLeft.empty() && clip.fxLeft.size() == clip.fxRight.size()) {
        mono.resize(clip.fxLeft.size());
        for (size_t i = 0; i < mono.size(); ++i)
            mono[i] = 0.5f * (clip.fxLeft[i] + clip.fxRight[i]);
    } else {
        mono = clip.data;
    }

    int root = -1;
    juce::String scale = "major";
    const bool ok = detectKeyChroma(mono, 44100.0, root, scale);  // instant, in-process
    if (effectsPanel) effectsPanel->onKeySuggestion(clip.clipId, ok, root, scale);
}
