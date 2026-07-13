#pragma once

#include "../EffectSystem.h"

// Parameter/UI model only — DSP runs in Python (backend/pipeline/effects/user_fx.py, type "tape":
// gentle saturation + tilt EQ + wobble, level-compensated). process() is a no-op.
class TapeEffect : public AudioEffect {
public:
    float amount = 0.0f;   // 0..1 macro → saturation + tilt
    float wobble = 0.5f;   // 0..1 chorus/flutter amount

    TapeEffect() {
        type = EffectType::Tape;
        name = "Tape";
        parameters["amount"] = EffectParameter("Amount", 0.0f, 0.0f, 1.0f, 0.0f, "");
        parameters["wobble"] = EffectParameter("Wobble", 0.5f, 0.0f, 1.0f, 0.5f, "");
    }

    bool isActive() const override { return amount > 1e-3f; }
    void ensureEngaged() override { if (amount < 1e-3f) amount = 0.5f; }

    void prepare(double, int) override {}
    void process(juce::AudioBuffer<float>&) override {}
    void reset() override {}

    void updateParameters() override {
        parameters["amount"].value = amount;
        parameters["wobble"].value = wobble;
    }

    void saveState(juce::XmlElement* xml) override {
        xml->setAttribute("amount", amount);
        xml->setAttribute("wobble", wobble);
        xml->setAttribute("bypass", bypass);
    }
    void loadState(juce::XmlElement* xml) override {
        amount = static_cast<float>(xml->getDoubleAttribute("amount", 0.0));
        wobble = static_cast<float>(xml->getDoubleAttribute("wobble", 0.5));
        bypass = xml->getBoolAttribute("bypass", false);
        updateParameters();
    }
};
