#pragma once

#include "../EffectSystem.h"

// Parameter/UI model only — DSP runs in Python (backend/pipeline/effects/user_fx.py, type "lofi":
// bitcrush + sample-rate downsample + band-limit). process() is a no-op.
class LoFiEffect : public AudioEffect {
public:
    float amount = 0.0f;     // 0..1 macro → bit/sample-rate crush
    float tone   = 6000.0f;  // Hz final low-pass

    LoFiEffect() {
        type = EffectType::LoFi;
        name = "Lo-Fi";
        parameters["amount"] = EffectParameter("Amount", 0.0f, 0.0f, 1.0f, 0.0f, "");
        parameters["tone"]   = EffectParameter("Tone", 6000.0f, 1000.0f, 12000.0f, 6000.0f, "Hz");
    }

    bool isActive() const override { return amount > 1e-3f; }
    void ensureEngaged() override { if (amount < 1e-3f) amount = 0.5f; }

    void prepare(double, int) override {}
    void process(juce::AudioBuffer<float>&) override {}
    void reset() override {}

    void updateParameters() override {
        parameters["amount"].value = amount;
        parameters["tone"].setDenormalized(tone);
    }

    void saveState(juce::XmlElement* xml) override {
        xml->setAttribute("amount", amount);
        xml->setAttribute("tone", tone);
        xml->setAttribute("bypass", bypass);
    }
    void loadState(juce::XmlElement* xml) override {
        amount = static_cast<float>(xml->getDoubleAttribute("amount", 0.0));
        tone   = static_cast<float>(xml->getDoubleAttribute("tone", 6000.0));
        bypass = xml->getBoolAttribute("bypass", false);
        updateParameters();
    }
};
