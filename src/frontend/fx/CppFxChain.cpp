#include "fx/CppFxChain.h"

#include "fx/effects/ReverbEffect.h"
#include "fx/effects/DelayEffect.h"
#include "fx/effects/ChorusEffect.h"
#include "fx/effects/DistortionEffect.h"
#include "fx/effects/FilterEffect.h"
#include "fx/effects/EqualizerEffect.h"
#include "fx/effects/TremoloEffect.h"
#include "fx/effects/PhaserEffect.h"
#include "fx/effects/PitchShiftEffect.h"

#include <algorithm>

namespace cppfx {
namespace {

// JSON helpers: read a numeric property with a fallback.
inline float jf(const juce::var& obj, const char* name, float def) {
    return obj.hasProperty(name) ? static_cast<float>(static_cast<double>(obj[name])) : def;
}
inline int ji(const juce::var& obj, const char* name, int def) {
    return obj.hasProperty(name) ? static_cast<int>(obj[name]) : def;
}

}  // namespace

int effectCostWeight(const juce::String& type) {
    if (type == "pitch")      return 6;
    // reverb is a nearest-interpolation + LUT-LFO plate (≈ a couple of one-poles per sample),
    // so it carries the same light cost weight as the cheap effects.
    if (type == "reverb")     return 1;
    if (type == "distortion") return 2;
    if (type == "delay")      return 2;
    if (type == "chorus")     return 2;
    if (type == "phaser")     return 2;
    return 1;  // filter / eq / tremolo
}

int effectDisplayCostWeight(const juce::String& type) {
    // Reverb + pitch are far heavier than the light effects even after optimization, so
    // the DISPLAYED waveform decimates them harder to keep the slider snappy. The played
    // audio is unaffected (it uses effectCostWeight). Tune these two for speed↔sharpness.
    if (type == "reverb") return 4;   // ≈F=2: detailed enough for the character sub-sliders
                                      // to show, still responsive (reverb DSP is optimized)
    if (type == "pitch")  return 16;  // -> ≈F=6 (FFT stretch is the most expensive)
    return effectCostWeight(type);    // every other effect: identical preview to before
}

int decimationFactor(int n, int totalWeight, int budget) {
    if (totalWeight < 1) totalWeight = 1;
    const int effBudget = std::max(1, budget / totalWeight);
    if (n <= effBudget) return 1;
    return std::min(kMaxDecim, (n + effBudget - 1) / effBudget);
}

std::vector<float> decimate(const std::vector<float>& dry, int F) {
    const int n = static_cast<int>(dry.size());
    if (F <= 1) return dry;  // plain copy
    const int m = (n + F - 1) / F;
    std::vector<float> out(m);
    for (int i = 0; i < m; ++i) {
        const int s = i * F, e = std::min(n, s + F);
        float acc = 0.0f;
        for (int k = s; k < e; ++k) acc += dry[k];
        out[i] = (e > s) ? acc / static_cast<float>(e - s) : 0.0f;
    }
    return out;
}

std::shared_ptr<AudioEffect> createFxEffect(const juce::String& type) {
    if (type == "reverb")     return std::make_shared<ReverbEffect>();
    if (type == "distortion") return std::make_shared<DistortionEffect>();
    if (type == "chorus")     return std::make_shared<ChorusEffect>();
    if (type == "delay")      return std::make_shared<DelayEffect>();
    if (type == "filter")     return std::make_shared<FilterEffect>();
    if (type == "eq")         return std::make_shared<EqualizerEffect>();
    if (type == "tremolo")    return std::make_shared<TremoloEffect>();
    if (type == "phaser")     return std::make_shared<PhaserEffect>();
    if (type == "pitch")      return std::make_shared<PitchShiftEffect>();
    return nullptr;  // legacy/unknown -> not rendered in C++
}

void configureFxEffect(AudioEffect& e, const juce::var& obj, double sampleRate) {
    e.enabled = true;
    e.bypass  = false;
    const float maxHz = 0.45f * static_cast<float>(sampleRate);  // safe below Nyquist
    auto clampHz = [maxHz](float hz) { return juce::jmin(hz, maxHz); };
    if (auto* r = dynamic_cast<ReverbEffect*>(&e)) {
        r->wetLevel   = jf(obj, "wet", 0.0f);
        r->decayTime  = jf(obj, "size", 0.5f);
        r->dampHigh   = jf(obj, "damp", 0.5f);
        r->preDelayMs = jf(obj, "predelay", 0.0f);
        r->diffusion  = jf(obj, "diffusion", 0.7f);
        r->dampLow    = jf(obj, "lowdamp", 0.0f);
        r->modulation = jf(obj, "modulation", 0.3f);
    } else if (auto* d = dynamic_cast<DelayEffect*>(&e)) {
        d->delayTimeMs   = jf(obj, "timeMs", 500.0f);
        d->feedbackAmount= jf(obj, "feedback", 0.5f);
        d->mix           = jf(obj, "mix", 0.0f);
        d->filterCutoff  = clampHz(jf(obj, "cutoff", 4000.0f));
    } else if (auto* c = dynamic_cast<ChorusEffect*>(&e)) {
        c->rate        = jf(obj, "rate", 1.0f);
        c->depth       = jf(obj, "depth", 0.5f);
        c->centreDelay = jf(obj, "centreDelayMs", 7.0f);
        c->feedback    = jf(obj, "feedback", 0.0f);
        c->mix         = jf(obj, "mix", 0.5f);
    } else if (auto* ds = dynamic_cast<DistortionEffect*>(&e)) {
        ds->drive          = jf(obj, "drive", 0.3f);
        ds->tone           = clampHz(jf(obj, "tone", 4000.0f));
        ds->mix            = jf(obj, "mix", 0.5f);
        ds->distortionType = ji(obj, "dtype", 0);
    } else if (auto* f = dynamic_cast<FilterEffect*>(&e)) {
        f->filterType = ji(obj, "filterType", 0);
        f->cutoff     = clampHz(jf(obj, "cutoff", 1000.0f));
        f->resonance  = jf(obj, "resonance", 0.0f);
        f->mix        = jf(obj, "mix", 1.0f);
    } else if (auto* q = dynamic_cast<EqualizerEffect*>(&e)) {
        q->lowGain    = jf(obj, "lowGain", 0.0f);
        q->lowFreq    = clampHz(jf(obj, "lowFreq", 100.0f));
        q->midGain    = jf(obj, "midGain", 0.0f);
        q->midFreq    = clampHz(jf(obj, "midFreq", 1000.0f));
        q->midQ       = jf(obj, "midQ", 1.0f);
        q->highGain   = jf(obj, "highGain", 0.0f);
        q->highFreq   = clampHz(jf(obj, "highFreq", 8000.0f));
        q->outputGain = jf(obj, "outputGain", 0.0f);
    } else if (auto* tr = dynamic_cast<TremoloEffect*>(&e)) {
        tr->amount = jf(obj, "amount", 0.0f);
        tr->rate   = jf(obj, "rate", 5.0f);
    } else if (auto* ph = dynamic_cast<PhaserEffect*>(&e)) {
        ph->amount = jf(obj, "amount", 0.0f);
        ph->rate   = jf(obj, "rate", 0.5f);
    } else if (auto* ps = dynamic_cast<PitchShiftEffect*>(&e)) {
        ps->semitones       = jf(obj, "semitones", 0.0f);
        ps->formantPreserve = 0.0f;   // full-wet pitch (mix stays 1.0)
    }
    e.updateParameters();
}

StereoBuffer processChain(std::vector<std::shared_ptr<AudioEffect>>& chain,
                          const std::vector<float>& decimated, int F, int outLength,
                          juce::AudioBuffer<float>& scratch) {
    StereoBuffer out;
    const int m = static_cast<int>(decimated.size());
    if (m <= 0 || outLength <= 0) return out;

    // Effects with internal latency (the pitch shifter) delay their output. Render
    // Lmax extra (silent) samples so the delayed real output flushes out, then trim
    // the leading Lmax so the wet aligns with the clip (no leading-silence gap).
    int Lmax = 0;
    for (auto& fx : chain) Lmax += fx->latencySamples();

    const int total = m + Lmax;
    scratch.setSize(1, total, false, false, true);  // reuse capacity, no clear/realloc
    float* chan = scratch.getWritePointer(0);
    std::copy(decimated.begin(), decimated.end(), chan);
    if (Lmax > 0) std::fill(chan + m, chan + total, 0.0f);

    // Render the (decimated) clip + flush tail. reset() first so modulation phase is
    // deterministic from clip start -> smooth morph / consistent commit.
    for (auto& fx : chain) {
        fx->reset();
        for (int off = 0; off < total; off += kBlockSize) {
            const int len = std::min(kBlockSize, total - off);
            float* sub[1] = { chan + off };
            juce::AudioBuffer<float> chunk(sub, 1, len);
            fx->process(chunk);
        }
    }

    // The aligned m-sample wet starts at offset Lmax. Upsample back to outLength
    // (linear) and duplicate mono -> stereo. F == 1 is an exact copy.
    const float* aligned = chan + Lmax;
    out.left.resize(outLength);
    if (F <= 1) {
        std::copy(aligned, aligned + std::min(m, outLength), out.left.begin());
    } else {
        for (int i = 0; i < outLength; ++i) {
            const float pos = static_cast<float>(i) / F;
            const int i0 = static_cast<int>(pos);
            const int i1 = std::min(m - 1, i0 + 1);
            const float frac = pos - i0;
            out.left[i] = aligned[i0] * (1.0f - frac) + aligned[i1] * frac;
        }
    }
    out.right = out.left;
    return out;
}

StereoBuffer renderChain(const std::vector<float>& dry, const std::string& effectsJson,
                         int sampleRate, int budget, bool useDisplayWeights) {
    if (dry.empty()) return {};
    juce::var parsed = juce::JSON::parse(juce::String(effectsJson));
    if (!parsed.isArray()) return {};

    const int n = static_cast<int>(dry.size());

    // Collect the C++-renderable effects (in order) + the chain's total cost weight,
    // then pick the decimation factor for `budget`. The audio commit passes
    // kWeightedBudget + audio weights (full quality); the display path passes
    // kPreviewBudget + display weights (heavier reverb/pitch -> snappier preview).
    std::vector<juce::var> objs;
    int totalWeight = 0;
    for (const auto& el : *parsed.getArray()) {
        if (!el.isObject()) continue;
        const juce::String type = el["type"].toString();
        if (createFxEffect(type) == nullptr) continue;  // legacy/non-C++ -> skipped
        objs.push_back(el);
        totalWeight += useDisplayWeights ? effectDisplayCostWeight(type)
                                         : effectCostWeight(type);
    }
    if (objs.empty()) return {};  // nothing C++-renderable

    const int F = decimationFactor(n, totalWeight, budget);
    const double sr = static_cast<double>(sampleRate) / F;

    std::vector<std::shared_ptr<AudioEffect>> chain;
    for (const auto& el : objs) {
        auto fx = createFxEffect(el["type"].toString());
        fx->prepare(sr, kBlockSize);
        configureFxEffect(*fx, el, sr);
        chain.push_back(std::move(fx));
    }

    const std::vector<float> decimated = decimate(dry, F);
    juce::AudioBuffer<float> scratch;
    return processChain(chain, decimated, F, n, scratch);
}

std::vector<float> renderDisplayMono(const std::vector<float>& dry,
                                     const std::string& effectsJson, int sampleRate) {
    // Same engine + the lighter kPreviewBudget AND display weights the live preview uses,
    // so the committed fxDisplay is byte-identical to the last preview frame (processChain
    // mono-duplicates L==R, so 0.5*(L+R) == L). Returns empty when nothing is renderable.
    StereoBuffer wet = renderChain(dry, effectsJson, sampleRate, kPreviewBudget,
                                   /*useDisplayWeights=*/true);
    return std::move(wet.left);
}

}  // namespace cppfx
