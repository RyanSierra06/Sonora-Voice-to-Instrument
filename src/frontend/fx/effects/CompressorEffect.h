#pragma once

#include "../EffectSystem.h"
#include <juce_dsp/juce_dsp.h>

// Studio-grade compressor with parallel compression support.
// Uses JUCE's Compressor DSP for transparent dynamics control.
class CompressorEffect : public AudioEffect {
private:
    juce::dsp::Compressor<float> compressor;
    juce::dsp::Gain<float> makeupGainDSP;
    juce::dsp::DryWetMixer<float> dryWetMixer;
    double currentSampleRate = 44100.0;

public:
    // Public members for editor binding
    float threshold = 0.0f;      // dB, -60 to 0
    float ratio = 4.0f;          // 1:1 to 20:1
    float attack = 10.0f;        // ms, 0.1 to 200
    float release = 100.0f;      // ms, 10 to 2000
    float makeupGain = 0.0f;     // dB, 0 to 30
    float mix = 1.0f;            // 0.0 to 1.0

    CompressorEffect() {
        type = EffectType::Compressor;
        name = "Compressor";

        parameters["threshold"] = EffectParameter("Threshold", 1.0f, -60.0f, 0.0f, 0.0f, "dB");
        parameters["ratio"] = EffectParameter("Ratio", 0.158f, 1.0f, 20.0f, 4.0f, ":1");
        parameters["attack"] = EffectParameter("Attack", 0.05f, 0.1f, 200.0f, 10.0f, "ms");
        parameters["release"] = EffectParameter("Release", 0.045f, 10.0f, 2000.0f, 100.0f, "ms");
        parameters["makeupGain"] = EffectParameter("Makeup", 0.0f, 0.0f, 30.0f, 0.0f, "dB");
        parameters["mix"] = EffectParameter("Mix", 1.0f, 0.0f, 1.0f, 1.0f, "%");
    }

    void prepare(double sampleRate, int maxBlockSize) override {
        currentSampleRate = sampleRate;

        juce::dsp::ProcessSpec spec;
        spec.sampleRate = sampleRate;
        spec.maximumBlockSize = static_cast<juce::uint32>(maxBlockSize);
        spec.numChannels = 1;

        compressor.prepare(spec);
        makeupGainDSP.prepare(spec);
        dryWetMixer.prepare(spec);

        updateParameters();
    }

    bool isActive() const override { return mix > 1e-3f && (threshold < -1e-3f || makeupGain > 1e-3f); }
    void ensureEngaged() override {
        if (mix < 1e-3f) mix = 1.0f;
        if (threshold > -1e-3f && makeupGain < 1e-3f) threshold = -18.0f;
    }

    void process(juce::AudioBuffer<float>& buffer) override {
        if (!enabled || bypass) return;

        const int numSamples = buffer.getNumSamples();
        juce::dsp::AudioBlock<float> block(buffer);

        // Push dry signal for parallel compression
        dryWetMixer.pushDrySamples(block);

        // Process sample-by-sample through compressor
        auto* data = buffer.getWritePointer(0);
        for (int i = 0; i < numSamples; ++i) {
            data[i] = compressor.processSample(0, data[i]);
        }

        // Apply makeup gain
        juce::dsp::ProcessContextReplacing<float> context(block);
        makeupGainDSP.process(context);

        // Mix wet/dry for parallel compression
        dryWetMixer.mixWetSamples(block);
    }

    void reset() override {
        compressor.reset();
        makeupGainDSP.reset();
        dryWetMixer.reset();
    }

    void updateParameters() override {
        parameters["threshold"].setDenormalized(threshold);
        parameters["ratio"].setDenormalized(ratio);
        parameters["attack"].setDenormalized(attack);
        parameters["release"].setDenormalized(release);
        parameters["makeupGain"].setDenormalized(makeupGain);
        parameters["mix"].value = mix;

        compressor.setThreshold(threshold);
        compressor.setRatio(ratio);
        compressor.setAttack(attack);
        compressor.setRelease(release);
        makeupGainDSP.setGainDecibels(makeupGain);
        dryWetMixer.setWetMixProportion(mix);
    }

    void saveState(juce::XmlElement* xml) override {
        xml->setAttribute("threshold", parameters["threshold"].value);
        xml->setAttribute("ratio", parameters["ratio"].value);
        xml->setAttribute("attack", parameters["attack"].value);
        xml->setAttribute("release", parameters["release"].value);
        xml->setAttribute("makeupGain", parameters["makeupGain"].value);
        xml->setAttribute("mix", parameters["mix"].value);
        xml->setAttribute("bypass", bypass);
    }

    void loadState(juce::XmlElement* xml) override {
        parameters["threshold"].value = static_cast<float>(xml->getDoubleAttribute("threshold", 1.0));
        parameters["ratio"].value = static_cast<float>(xml->getDoubleAttribute("ratio", 0.158));
        parameters["attack"].value = static_cast<float>(xml->getDoubleAttribute("attack", 0.05));
        parameters["release"].value = static_cast<float>(xml->getDoubleAttribute("release", 0.045));
        parameters["makeupGain"].value = static_cast<float>(xml->getDoubleAttribute("makeupGain", 0.0));
        parameters["mix"].value = static_cast<float>(xml->getDoubleAttribute("mix", 1.0));
        bypass = xml->getBoolAttribute("bypass", false);

        // Sync public members from parameters
        threshold = parameters["threshold"].getDenormalized();
        ratio = parameters["ratio"].getDenormalized();
        attack = parameters["attack"].getDenormalized();
        release = parameters["release"].getDenormalized();
        makeupGain = parameters["makeupGain"].getDenormalized();
        mix = parameters["mix"].value;

        updateParameters();
    }
};
