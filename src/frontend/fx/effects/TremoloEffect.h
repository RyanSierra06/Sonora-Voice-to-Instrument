#pragma once

#include "../EffectSystem.h"
#include <cmath>

// Rhythmic amplitude LFO. The high-quality render runs in Python
// (backend/pipeline/effects/user_fx.py, native "tremolo"); this real C++ DSP exists for the LIVE
// preview (LiveFxPreviewProcessor) and mirrors the Python formula exactly:
//   lfo = 1 - amount*(0.5 - 0.5*cos(2*pi*rate*t))
class TremoloEffect : public AudioEffect {
private:
    double currentSampleRate = 44100.0;
    double lfoPhase = 0.0;   // radians; advanced per sample, reset at clip start

public:
    float amount = 0.0f;   // 0..1 depth
    float rate   = 5.0f;   // Hz

    TremoloEffect() {
        type = EffectType::Tremolo;
        name = "Tremolo";
        parameters["amount"] = EffectParameter("Amount", 0.0f, 0.0f, 1.0f, 0.0f, "");
        parameters["rate"]   = EffectParameter("Rate", 5.0f, 0.1f, 14.0f, 5.0f, "Hz");
    }

    bool isActive() const override { return amount > 1e-3f; }
    void ensureEngaged() override { if (amount < 1e-3f) amount = 0.5f; }

    void prepare(double sampleRate, int) override {
        currentSampleRate = sampleRate;
        lfoPhase = 0.0;
        updateParameters();
    }

    void process(juce::AudioBuffer<float>& buffer) override {
        if (!enabled || bypass) return;
        const int numSamples = buffer.getNumSamples();
        auto* data = buffer.getWritePointer(0);
        const double inc = 2.0 * M_PI * static_cast<double>(rate) / currentSampleRate;
        for (int i = 0; i < numSamples; ++i) {
            const float lfo = 1.0f - amount * (0.5f - 0.5f * static_cast<float>(std::cos(lfoPhase)));
            data[i] *= lfo;
            lfoPhase += inc;
            if (lfoPhase >= 2.0 * M_PI) lfoPhase -= 2.0 * M_PI;
        }
    }

    void reset() override { lfoPhase = 0.0; }

    void updateParameters() override {
        parameters["amount"].value = amount;
        parameters["rate"].setDenormalized(rate);
    }

    void saveState(juce::XmlElement* xml) override {
        xml->setAttribute("amount", amount);
        xml->setAttribute("rate", rate);
        xml->setAttribute("bypass", bypass);
    }
    void loadState(juce::XmlElement* xml) override {
        amount = static_cast<float>(xml->getDoubleAttribute("amount", 0.0));
        rate   = static_cast<float>(xml->getDoubleAttribute("rate", 5.0));
        bypass = xml->getBoolAttribute("bypass", false);
        updateParameters();
    }
};
