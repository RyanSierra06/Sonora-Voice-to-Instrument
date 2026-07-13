#pragma once

#include "../EffectSystem.h"

// Parameter/UI model only — DSP runs in Python (backend/pipeline/effects/user_fx.py, type
// "telephone": band-pass + GSM codec crunch). process() is a no-op.
class TelephoneEffect : public AudioEffect {
public:
    float amount = 0.0f;   // 0..1 macro → band-pass narrowing + GSM crunch
    float drive  = 0.3f;   // 0..1 extra crunch

    TelephoneEffect() {
        type = EffectType::Telephone;
        name = "Telephone";
        parameters["amount"] = EffectParameter("Amount", 0.0f, 0.0f, 1.0f, 0.0f, "");
        parameters["drive"]  = EffectParameter("Drive", 0.3f, 0.0f, 1.0f, 0.3f, "");
    }

    bool isActive() const override { return amount > 1e-3f; }
    void ensureEngaged() override { if (amount < 1e-3f) amount = 0.5f; }

    void prepare(double, int) override {}
    void process(juce::AudioBuffer<float>&) override {}
    void reset() override {}

    void updateParameters() override {
        parameters["amount"].value = amount;
        parameters["drive"].value = drive;
    }

    void saveState(juce::XmlElement* xml) override {
        xml->setAttribute("amount", amount);
        xml->setAttribute("drive", drive);
        xml->setAttribute("bypass", bypass);
    }
    void loadState(juce::XmlElement* xml) override {
        amount = static_cast<float>(xml->getDoubleAttribute("amount", 0.0));
        drive  = static_cast<float>(xml->getDoubleAttribute("drive", 0.3));
        bypass = xml->getBoolAttribute("bypass", false);
        updateParameters();
    }
};
