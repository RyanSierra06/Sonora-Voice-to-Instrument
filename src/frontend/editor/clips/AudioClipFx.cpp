// Cold (edit/save-time) AudioClip methods that touch the concrete effect types.
// Moved out of AudioClip.h so the header no longer inlines ~300 lines of
// per-effect serialization/cloning.
#include "editor/clips/AudioClip.h"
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
#include "fx/effects/PhaserEffect.h"
#include "fx/effects/LoFiEffect.h"
#include "fx/effects/TapeEffect.h"
#include "fx/effects/TelephoneEffect.h"
#include "fx/effects/FlangerEffect.h"
#include "fx/effects/TremoloEffect.h"
#include "fx/effects/AutoPanEffect.h"

juce::String AudioClip::effectsJson() const {
    juce::Array<juce::var> arr;
    for (const auto& e : effects) {
        if (!e || !e->enabled || e->bypass) continue;
        auto* o = new juce::DynamicObject();
        if (auto* r = dynamic_cast<ReverbEffect*>(e.get())) {
            o->setProperty("type", "reverb");
            o->setProperty("wet", r->wetLevel);
            o->setProperty("size", r->decayTime);
            o->setProperty("damp", r->dampHigh);
            o->setProperty("predelay", r->preDelayMs);
            o->setProperty("diffusion", r->diffusion);
            o->setProperty("lowdamp", r->dampLow);
            o->setProperty("modulation", r->modulation);
        } else if (auto* d = dynamic_cast<DelayEffect*>(e.get())) {
            o->setProperty("type", "delay");
            o->setProperty("timeMs", d->delayTimeMs);
            o->setProperty("feedback", d->feedbackAmount);
            o->setProperty("mix", d->mix);
            o->setProperty("cutoff", d->filterCutoff);
        } else if (auto* p = dynamic_cast<PitchShiftEffect*>(e.get())) {
            o->setProperty("type", "pitch");
            o->setProperty("semitones", p->semitones);
        } else if (auto* c = dynamic_cast<CompressorEffect*>(e.get())) {
            o->setProperty("type", "compressor");
            o->setProperty("thresholdDb", c->threshold);
            o->setProperty("ratio", c->ratio);
            o->setProperty("attackMs", c->attack);
            o->setProperty("releaseMs", c->release);
            o->setProperty("makeupDb", c->makeupGain);
        } else if (auto* q = dynamic_cast<EqualizerEffect*>(e.get())) {
            o->setProperty("type", "eq");
            o->setProperty("lowGain", q->lowGain);   o->setProperty("lowFreq", q->lowFreq);
            o->setProperty("midGain", q->midGain);   o->setProperty("midFreq", q->midFreq);
            o->setProperty("midQ", q->midQ);
            o->setProperty("highGain", q->highGain); o->setProperty("highFreq", q->highFreq);
            o->setProperty("outputGain", q->outputGain);
        } else if (auto* ch = dynamic_cast<ChorusEffect*>(e.get())) {
            o->setProperty("type", "chorus");
            o->setProperty("rate", ch->rate);   o->setProperty("depth", ch->depth);
            o->setProperty("centreDelayMs", ch->centreDelay);
            o->setProperty("feedback", ch->feedback); o->setProperty("mix", ch->mix);
        } else if (auto* ds = dynamic_cast<DistortionEffect*>(e.get())) {
            o->setProperty("type", "distortion");
            o->setProperty("drive", ds->drive);
            o->setProperty("tone", ds->tone);
            o->setProperty("mix", ds->mix);
            o->setProperty("dtype", ds->distortionType);  // 0 soft, 1 hard, 2 tape
        } else if (auto* f = dynamic_cast<FilterEffect*>(e.get())) {
            o->setProperty("type", "filter");
            o->setProperty("filterType", f->filterType);
            o->setProperty("cutoff", f->cutoff);
            o->setProperty("resonance", f->resonance);
            o->setProperty("mix", f->mix);
        } else if (auto* l = dynamic_cast<LimiterEffect*>(e.get())) {
            o->setProperty("type", "limiter");
            o->setProperty("thresholdDb", l->threshold);
            o->setProperty("releaseMs", l->release);
        } else if (auto* g = dynamic_cast<NoiseGateEffect*>(e.get())) {
            o->setProperty("type", "gate");
            o->setProperty("thresholdDb", g->threshold);
            o->setProperty("attackMs", g->attack);
            o->setProperty("releaseMs", g->release);
            o->setProperty("range", g->range);
        } else if (auto* ph = dynamic_cast<PhaserEffect*>(e.get())) {
            o->setProperty("type", "phaser");
            o->setProperty("amount", ph->amount);
            o->setProperty("rate", ph->rate);
        } else if (auto* lf = dynamic_cast<LoFiEffect*>(e.get())) {
            o->setProperty("type", "lofi");
            o->setProperty("amount", lf->amount);
            o->setProperty("tone", lf->tone);
        } else if (auto* tp = dynamic_cast<TapeEffect*>(e.get())) {
            o->setProperty("type", "tape");
            o->setProperty("amount", tp->amount);
            o->setProperty("wobble", tp->wobble);
        } else if (auto* te = dynamic_cast<TelephoneEffect*>(e.get())) {
            o->setProperty("type", "telephone");
            o->setProperty("amount", te->amount);
            o->setProperty("drive", te->drive);
        } else if (auto* fl = dynamic_cast<FlangerEffect*>(e.get())) {
            o->setProperty("type", "flanger");
            o->setProperty("amount", fl->amount);
            o->setProperty("rate", fl->rate);
        } else if (auto* tr = dynamic_cast<TremoloEffect*>(e.get())) {
            o->setProperty("type", "tremolo");
            o->setProperty("amount", tr->amount);
            o->setProperty("rate", tr->rate);
        } else if (auto* ap = dynamic_cast<AutoPanEffect*>(e.get())) {
            o->setProperty("type", "autopan");
            o->setProperty("amount", ap->amount);
            o->setProperty("rate", ap->rate);
        } else {
            delete o; continue;
        }
        arr.add(juce::var(o));
    }
    return juce::JSON::toString(juce::var(arr), true);
}

void AudioClip::deepCopyEffects() {
    std::vector<std::shared_ptr<AudioEffect>> newEffects;
    for (auto& e : effects) {
        if (!e) continue;
        if (e->type == EffectType::Reverb) {
            auto* src = dynamic_cast<ReverbEffect*>(e.get());
            auto clone = std::make_shared<ReverbEffect>();
            clone->preDelayMs = src->preDelayMs;
            clone->decayTime = src->decayTime;
            clone->diffusion = src->diffusion;
            clone->dampHigh = src->dampHigh;
            clone->dampLow = src->dampLow;
            clone->modulation = src->modulation;
            clone->wetLevel = src->wetLevel;
            clone->bypass = src->bypass;
            clone->enabled = src->enabled;
            clone->updateParameters();
            newEffects.push_back(clone);
        } else if (e->type == EffectType::Delay) {
            auto* src = dynamic_cast<DelayEffect*>(e.get());
            auto clone = std::make_shared<DelayEffect>();
            clone->delayTimeMs = src->delayTimeMs;
            clone->feedbackAmount = src->feedbackAmount;
            clone->mix = src->mix;
            clone->filterCutoff = src->filterCutoff;
            clone->modDepth = src->modDepth;
            clone->modRate = src->modRate;
            clone->bypass = src->bypass;
            clone->enabled = src->enabled;
            clone->updateParameters();
            newEffects.push_back(clone);
        } else if (e->type == EffectType::PitchShift) {
            auto* src = dynamic_cast<PitchShiftEffect*>(e.get());
            auto clone = std::make_shared<PitchShiftEffect>();
            clone->semitones = src->semitones;
            clone->formantPreserve = src->formantPreserve;
            clone->bypass = src->bypass;
            clone->enabled = src->enabled;
            clone->updateParameters();
            newEffects.push_back(clone);
        } else if (e->type == EffectType::Compressor) {
            auto* src = dynamic_cast<CompressorEffect*>(e.get());
            auto clone = std::make_shared<CompressorEffect>();
            clone->threshold = src->threshold;
            clone->ratio = src->ratio;
            clone->attack = src->attack;
            clone->release = src->release;
            clone->makeupGain = src->makeupGain;
            clone->mix = src->mix;
            clone->bypass = src->bypass;
            clone->enabled = src->enabled;
            clone->updateParameters();
            newEffects.push_back(clone);
        } else if (e->type == EffectType::Equalizer) {
            auto* src = dynamic_cast<EqualizerEffect*>(e.get());
            auto clone = std::make_shared<EqualizerEffect>();
            clone->lowGain = src->lowGain;
            clone->lowFreq = src->lowFreq;
            clone->midGain = src->midGain;
            clone->midFreq = src->midFreq;
            clone->midQ = src->midQ;
            clone->highGain = src->highGain;
            clone->highFreq = src->highFreq;
            clone->outputGain = src->outputGain;
            clone->bypass = src->bypass;
            clone->enabled = src->enabled;
            clone->updateParameters();
            newEffects.push_back(clone);
        } else if (e->type == EffectType::Chorus) {
            auto* src = dynamic_cast<ChorusEffect*>(e.get());
            auto clone = std::make_shared<ChorusEffect>();
            clone->rate = src->rate;
            clone->depth = src->depth;
            clone->mix = src->mix;
            clone->feedback = src->feedback;
            clone->centreDelay = src->centreDelay;
            clone->bypass = src->bypass;
            clone->enabled = src->enabled;
            clone->updateParameters();
            newEffects.push_back(clone);
        } else if (e->type == EffectType::Distortion) {
            auto* src = dynamic_cast<DistortionEffect*>(e.get());
            auto clone = std::make_shared<DistortionEffect>();
            clone->drive = src->drive;
            clone->tone = src->tone;
            clone->mix = src->mix;
            clone->distortionType = src->distortionType;
            clone->bypass = src->bypass;
            clone->enabled = src->enabled;
            clone->updateParameters();
            newEffects.push_back(clone);
        } else if (e->type == EffectType::Filter) {
            auto* src = dynamic_cast<FilterEffect*>(e.get());
            auto clone = std::make_shared<FilterEffect>();
            clone->cutoff = src->cutoff;
            clone->resonance = src->resonance;
            clone->mix = src->mix;
            clone->filterType = src->filterType;
            clone->bypass = src->bypass;
            clone->enabled = src->enabled;
            clone->updateParameters();
            newEffects.push_back(clone);
        } else if (e->type == EffectType::Limiter) {
            auto* src = dynamic_cast<LimiterEffect*>(e.get());
            auto clone = std::make_shared<LimiterEffect>();
            clone->threshold = src->threshold;
            clone->release = src->release;
            clone->ceiling = src->ceiling;
            clone->bypass = src->bypass;
            clone->enabled = src->enabled;
            clone->updateParameters();
            newEffects.push_back(clone);
        } else if (e->type == EffectType::NoiseGate) {
            auto* src = dynamic_cast<NoiseGateEffect*>(e.get());
            auto clone = std::make_shared<NoiseGateEffect>();
            clone->threshold = src->threshold;
            clone->attack = src->attack;
            clone->release = src->release;
            clone->range = src->range;
            clone->bypass = src->bypass;
            clone->enabled = src->enabled;
            clone->updateParameters();
            newEffects.push_back(clone);
        } else if (e->type == EffectType::Phaser) {
            auto* src = dynamic_cast<PhaserEffect*>(e.get());
            auto clone = std::make_shared<PhaserEffect>();
            clone->amount = src->amount;
            clone->rate = src->rate;
            clone->bypass = src->bypass;
            clone->enabled = src->enabled;
            clone->updateParameters();
            newEffects.push_back(clone);
        } else if (e->type == EffectType::LoFi) {
            auto* src = dynamic_cast<LoFiEffect*>(e.get());
            auto clone = std::make_shared<LoFiEffect>();
            clone->amount = src->amount;
            clone->tone = src->tone;
            clone->bypass = src->bypass;
            clone->enabled = src->enabled;
            clone->updateParameters();
            newEffects.push_back(clone);
        } else if (e->type == EffectType::Tape) {
            auto* src = dynamic_cast<TapeEffect*>(e.get());
            auto clone = std::make_shared<TapeEffect>();
            clone->amount = src->amount;
            clone->wobble = src->wobble;
            clone->bypass = src->bypass;
            clone->enabled = src->enabled;
            clone->updateParameters();
            newEffects.push_back(clone);
        } else if (e->type == EffectType::Telephone) {
            auto* src = dynamic_cast<TelephoneEffect*>(e.get());
            auto clone = std::make_shared<TelephoneEffect>();
            clone->amount = src->amount;
            clone->drive = src->drive;
            clone->bypass = src->bypass;
            clone->enabled = src->enabled;
            clone->updateParameters();
            newEffects.push_back(clone);
        } else if (e->type == EffectType::Flanger) {
            auto* src = dynamic_cast<FlangerEffect*>(e.get());
            auto clone = std::make_shared<FlangerEffect>();
            clone->amount = src->amount;
            clone->rate = src->rate;
            clone->bypass = src->bypass;
            clone->enabled = src->enabled;
            clone->updateParameters();
            newEffects.push_back(clone);
        } else if (e->type == EffectType::Tremolo) {
            auto* src = dynamic_cast<TremoloEffect*>(e.get());
            auto clone = std::make_shared<TremoloEffect>();
            clone->amount = src->amount;
            clone->rate = src->rate;
            clone->bypass = src->bypass;
            clone->enabled = src->enabled;
            clone->updateParameters();
            newEffects.push_back(clone);
        } else if (e->type == EffectType::AutoPan) {
            auto* src = dynamic_cast<AutoPanEffect*>(e.get());
            auto clone = std::make_shared<AutoPanEffect>();
            clone->amount = src->amount;
            clone->rate = src->rate;
            clone->bypass = src->bypass;
            clone->enabled = src->enabled;
            clone->updateParameters();
            newEffects.push_back(clone);
        }
    }
    effects = std::move(newEffects);
}
