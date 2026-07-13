#pragma once

#include "../EffectSystem.h"
#include <juce_dsp/juce_dsp.h>

// Studio-grade noise gate for cutting unwanted noise below a threshold.
// Uses JUCE's NoiseGate DSP with configurable attack, release, and range.
class NoiseGateEffect : public AudioEffect {
private:
    juce::dsp::NoiseGate<float> gate;
    double currentSampleRate = 44100.0;

public:
    // Public members for editor binding
    float threshold = -40.0f;   // dB, -80 to 0
    float attack = 1.0f;        // ms, 0.1 to 50
    float release = 100.0f;     // ms, 10 to 500
    float range = 10.0f;        // ratio, 1 to 100

    NoiseGateEffect() {
        type = EffectType::NoiseGate;
        name = "Noise Gate";

        parameters["threshold"] = EffectParameter("Threshold", 0.5f, -80.0f, 0.0f, -40.0f, "dB");
        parameters["attack"] = EffectParameter("Attack", 0.018f, 0.1f, 50.0f, 1.0f, "ms");
        parameters["release"] = EffectParameter("Release", 0.184f, 10.0f, 500.0f, 100.0f, "ms");
        parameters["range"] = EffectParameter("Range", 0.091f, 1.0f, 100.0f, 10.0f, "");
    }

    void prepare(double sampleRate, int maxBlockSize) override {
        currentSampleRate = sampleRate;

        juce::dsp::ProcessSpec spec;
        spec.sampleRate = sampleRate;
        spec.maximumBlockSize = static_cast<juce::uint32>(maxBlockSize);
        spec.numChannels = 1;

        gate.prepare(spec);
        updateParameters();
    }

    bool isActive() const override { return threshold > -79.9f; }
    void ensureEngaged() override { if (threshold <= -79.9f) threshold = -40.0f; }

    void process(juce::AudioBuffer<float>& buffer) override {
        if (!enabled || bypass) return;

        juce::dsp::AudioBlock<float> block(buffer);
        juce::dsp::ProcessContextReplacing<float> context(block);
        gate.process(context);
    }

    void reset() override {
        gate.reset();
    }

    void updateParameters() override {
        parameters["threshold"].setDenormalized(threshold);
        parameters["attack"].setDenormalized(attack);
        parameters["release"].setDenormalized(release);
        parameters["range"].setDenormalized(range);

        gate.setThreshold(threshold);
        gate.setAttack(attack);
        gate.setRelease(release);
        gate.setRatio(range);
    }

    void saveState(juce::XmlElement* xml) override {
        xml->setAttribute("threshold", parameters["threshold"].value);
        xml->setAttribute("attack", parameters["attack"].value);
        xml->setAttribute("release", parameters["release"].value);
        xml->setAttribute("range", parameters["range"].value);
        xml->setAttribute("bypass", bypass);
    }

    void loadState(juce::XmlElement* xml) override {
        parameters["threshold"].value = static_cast<float>(xml->getDoubleAttribute("threshold", 0.5));
        parameters["attack"].value = static_cast<float>(xml->getDoubleAttribute("attack", 0.018));
        parameters["release"].value = static_cast<float>(xml->getDoubleAttribute("release", 0.184));
        parameters["range"].value = static_cast<float>(xml->getDoubleAttribute("range", 0.091));
        bypass = xml->getBoolAttribute("bypass", false);

        threshold = parameters["threshold"].getDenormalized();
        attack = parameters["attack"].getDenormalized();
        release = parameters["release"].getDenormalized();
        range = parameters["range"].getDenormalized();

        updateParameters();
    }
};
