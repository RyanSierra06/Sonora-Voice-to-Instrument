#pragma once

#include "../EffectSystem.h"
#include <juce_dsp/juce_dsp.h>

// Studio-grade chorus effect for lush stereo widening and thickening.
// Uses JUCE's Chorus DSP with configurable rate, depth, and feedback.
class ChorusEffect : public AudioEffect {
private:
    juce::dsp::Chorus<float> chorus;
    double currentSampleRate = 44100.0;

public:
    // Public members for editor binding
    float rate = 1.0f;          // Hz, 0.1 to 10
    float depth = 0.5f;         // 0.0 to 1.0
    float mix = 0.5f;           // 0.0 to 1.0
    float feedback = 0.0f;      // -1.0 to 1.0
    float centreDelay = 7.0f;   // ms, 1 to 30

    ChorusEffect() {
        type = EffectType::Chorus;
        name = "Chorus";

        parameters["rate"] = EffectParameter("Rate", 0.091f, 0.1f, 10.0f, 1.0f, "Hz");
        parameters["depth"] = EffectParameter("Depth", 0.5f, 0.0f, 1.0f, 0.5f, "");
        parameters["mix"] = EffectParameter("Mix", 0.5f, 0.0f, 1.0f, 0.5f, "%");
        parameters["feedback"] = EffectParameter("Feedback", 0.5f, -1.0f, 1.0f, 0.0f, "");
        parameters["centreDelay"] = EffectParameter("Delay", 0.207f, 1.0f, 30.0f, 7.0f, "ms");
    }

    void prepare(double sampleRate, int maxBlockSize) override {
        currentSampleRate = sampleRate;

        juce::dsp::ProcessSpec spec;
        spec.sampleRate = sampleRate;
        spec.maximumBlockSize = static_cast<juce::uint32>(maxBlockSize);
        spec.numChannels = 1;

        chorus.prepare(spec);
        updateParameters();
    }

    bool isActive() const override { return mix > 1e-3f; }
    void ensureEngaged() override { if (mix < 1e-3f) mix = 0.5f; }

    void process(juce::AudioBuffer<float>& buffer) override {
        if (!enabled || bypass) return;

        juce::dsp::AudioBlock<float> block(buffer);
        juce::dsp::ProcessContextReplacing<float> context(block);
        chorus.process(context);
    }

    void reset() override {
        chorus.reset();
    }

    void updateParameters() override {
        parameters["rate"].setDenormalized(rate);
        parameters["depth"].value = depth;
        parameters["mix"].value = mix;
        parameters["feedback"].setDenormalized(feedback);
        parameters["centreDelay"].setDenormalized(centreDelay);

        chorus.setRate(rate);
        chorus.setDepth(depth);
        chorus.setMix(mix);
        chorus.setFeedback(feedback);
        chorus.setCentreDelay(centreDelay);
    }

    void saveState(juce::XmlElement* xml) override {
        xml->setAttribute("rate", parameters["rate"].value);
        xml->setAttribute("depth", parameters["depth"].value);
        xml->setAttribute("mix", parameters["mix"].value);
        xml->setAttribute("feedback", parameters["feedback"].value);
        xml->setAttribute("centreDelay", parameters["centreDelay"].value);
        xml->setAttribute("bypass", bypass);
    }

    void loadState(juce::XmlElement* xml) override {
        parameters["rate"].value = static_cast<float>(xml->getDoubleAttribute("rate", 0.091));
        parameters["depth"].value = static_cast<float>(xml->getDoubleAttribute("depth", 0.5));
        parameters["mix"].value = static_cast<float>(xml->getDoubleAttribute("mix", 0.5));
        parameters["feedback"].value = static_cast<float>(xml->getDoubleAttribute("feedback", 0.5));
        parameters["centreDelay"].value = static_cast<float>(xml->getDoubleAttribute("centreDelay", 0.207));
        bypass = xml->getBoolAttribute("bypass", false);

        rate = parameters["rate"].getDenormalized();
        depth = parameters["depth"].value;
        mix = parameters["mix"].value;
        feedback = parameters["feedback"].getDenormalized();
        centreDelay = parameters["centreDelay"].getDenormalized();

        updateParameters();
    }
};
