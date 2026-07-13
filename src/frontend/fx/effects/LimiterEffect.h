#pragma once

#include "../EffectSystem.h"
#include <juce_dsp/juce_dsp.h>

// Studio-grade brickwall limiter for preventing clipping and maximizing loudness.
// Uses JUCE's Limiter DSP with adjustable ceiling.
class LimiterEffect : public AudioEffect {
private:
    juce::dsp::Limiter<float> limiter;
    juce::dsp::Gain<float> ceilingGain;
    double currentSampleRate = 44100.0;

public:
    // Public members for editor binding
    float threshold = 0.0f;     // dB, -30 to 0
    float release = 100.0f;     // ms, 10 to 1000
    float ceiling = 0.0f;       // dB, -6 to 0

    LimiterEffect() {
        type = EffectType::Limiter;
        name = "Limiter";

        parameters["threshold"] = EffectParameter("Threshold", 1.0f, -30.0f, 0.0f, 0.0f, "dB");
        parameters["release"] = EffectParameter("Release", 0.091f, 10.0f, 1000.0f, 100.0f, "ms");
        parameters["ceiling"] = EffectParameter("Ceiling", 1.0f, -6.0f, 0.0f, 0.0f, "dB");
    }

    void prepare(double sampleRate, int maxBlockSize) override {
        currentSampleRate = sampleRate;

        juce::dsp::ProcessSpec spec;
        spec.sampleRate = sampleRate;
        spec.maximumBlockSize = static_cast<juce::uint32>(maxBlockSize);
        spec.numChannels = 1;

        limiter.prepare(spec);
        ceilingGain.prepare(spec);

        updateParameters();
    }

    bool isActive() const override { return threshold < -1e-3f; }
    void ensureEngaged() override { if (threshold > -1e-3f) threshold = -3.0f; }

    void process(juce::AudioBuffer<float>& buffer) override {
        if (!enabled || bypass) return;

        juce::dsp::AudioBlock<float> block(buffer);
        juce::dsp::ProcessContextReplacing<float> context(block);

        limiter.process(context);
        ceilingGain.process(context);
    }

    void reset() override {
        limiter.reset();
        ceilingGain.reset();
    }

    void updateParameters() override {
        parameters["threshold"].setDenormalized(threshold);
        parameters["release"].setDenormalized(release);
        parameters["ceiling"].setDenormalized(ceiling);

        limiter.setThreshold(threshold);
        limiter.setRelease(release);
        ceilingGain.setGainDecibels(ceiling);
    }

    void saveState(juce::XmlElement* xml) override {
        xml->setAttribute("threshold", parameters["threshold"].value);
        xml->setAttribute("release", parameters["release"].value);
        xml->setAttribute("ceiling", parameters["ceiling"].value);
        xml->setAttribute("bypass", bypass);
    }

    void loadState(juce::XmlElement* xml) override {
        parameters["threshold"].value = static_cast<float>(xml->getDoubleAttribute("threshold", 1.0));
        parameters["release"].value = static_cast<float>(xml->getDoubleAttribute("release", 0.091));
        parameters["ceiling"].value = static_cast<float>(xml->getDoubleAttribute("ceiling", 1.0));
        bypass = xml->getBoolAttribute("bypass", false);

        threshold = parameters["threshold"].getDenormalized();
        release = parameters["release"].getDenormalized();
        ceiling = parameters["ceiling"].getDenormalized();

        updateParameters();
    }
};
