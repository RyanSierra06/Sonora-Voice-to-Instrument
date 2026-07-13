#pragma once

#include "../EffectSystem.h"

// Parameter/UI model only — DSP runs in Python (backend/pipeline/effects/user_fx.py, native type
// "autopan": equal-power stereo panning LFO). No-op DSP here.
class AutoPanEffect : public AudioEffect {
public:
    float amount = 0.0f;   // 0..1 pan depth
    float rate   = 2.0f;   // Hz

    AutoPanEffect() {
        type = EffectType::AutoPan;
        name = "Auto-Pan";
        parameters["amount"] = EffectParameter("Amount", 0.0f, 0.0f, 1.0f, 0.0f, "");
        parameters["rate"]   = EffectParameter("Rate", 2.0f, 0.05f, 8.0f, 2.0f, "Hz");
    }

    bool isActive() const override { return amount > 1e-3f; }
    void ensureEngaged() override { if (amount < 1e-3f) amount = 0.5f; }

    void prepare(double, int) override {}
    void process(juce::AudioBuffer<float>&) override {}
    void reset() override {}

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
        rate   = static_cast<float>(xml->getDoubleAttribute("rate", 2.0));
        bypass = xml->getBoolAttribute("bypass", false);
        updateParameters();
    }
};
