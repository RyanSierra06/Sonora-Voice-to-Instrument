#pragma once

#include "../EffectSystem.h"
#include <juce_dsp/juce_dsp.h>

// Sweeping all-pass phaser. The high-quality render runs in the Python pedalboard
// pipeline (backend/pipeline/effects/user_fx.py, type "phaser"); this real C++ DSP exists for the
// LIVE preview (LiveFxPreviewProcessor), mapped to mirror pedalboard.Phaser:
//   rate_hz=rate, depth=amount, feedback=0.5*amount, mix=amount.
class PhaserEffect : public AudioEffect {
private:
    juce::dsp::Phaser<float> phaser;

public:
    float amount = 0.0f;   // 0..1 macro → depth / feedback / mix
    float rate   = 0.5f;   // Hz

    PhaserEffect() {
        type = EffectType::Phaser;
        name = "Phaser";
        parameters["amount"] = EffectParameter("Amount", 0.0f, 0.0f, 1.0f, 0.0f, "");
        parameters["rate"]   = EffectParameter("Rate", 0.5f, 0.05f, 8.0f, 0.5f, "Hz");
    }

    bool isActive() const override { return amount > 1e-3f; }
    void ensureEngaged() override { if (amount < 1e-3f) amount = 0.5f; }

    void prepare(double sampleRate, int maxBlockSize) override {
        juce::dsp::ProcessSpec spec;
        spec.sampleRate = sampleRate;
        spec.maximumBlockSize = static_cast<juce::uint32>(maxBlockSize);
        spec.numChannels = 1;
        phaser.prepare(spec);
        updateParameters();
    }

    void process(juce::AudioBuffer<float>& buffer) override {
        if (!enabled || bypass) return;
        juce::dsp::AudioBlock<float> block(buffer);
        juce::dsp::ProcessContextReplacing<float> context(block);
        phaser.process(context);
    }

    void reset() override { phaser.reset(); }

    void updateParameters() override {
        parameters["amount"].value = amount;
        parameters["rate"].setDenormalized(rate);

        phaser.setRate(rate);
        phaser.setDepth(amount);
        phaser.setFeedback(0.5f * amount);
        phaser.setMix(amount);
        phaser.setCentreFrequency(1000.0f);
    }

    void saveState(juce::XmlElement* xml) override {
        xml->setAttribute("amount", amount);
        xml->setAttribute("rate", rate);
        xml->setAttribute("bypass", bypass);
    }
    void loadState(juce::XmlElement* xml) override {
        amount = static_cast<float>(xml->getDoubleAttribute("amount", 0.0));
        rate   = static_cast<float>(xml->getDoubleAttribute("rate", 0.5));
        bypass = xml->getBoolAttribute("bypass", false);
        updateParameters();
    }
};
