#pragma once

#include "../EffectSystem.h"
#include <juce_dsp/juce_dsp.h>

// Studio-grade multi-mode resonant filter using JUCE's LadderFilter.
// Supports LP12, HP12, BP12, and LP24 modes with resonance control.
class FilterEffect : public AudioEffect {
private:
    juce::dsp::LadderFilter<float> ladderFilter;
    juce::dsp::DryWetMixer<float> dryWetMixer;
    double currentSampleRate = 44100.0;

public:
    // Public members for editor binding
    float cutoff = 1000.0f;     // Hz, 20 to 20000
    float resonance = 0.0f;     // 0.0 to 1.0
    float mix = 1.0f;           // 0.0 to 1.0
    int filterType = 0;         // 0=LP12, 1=HP12, 2=BP12, 3=LP24

    FilterEffect() {
        type = EffectType::Filter;
        name = "Filter";

        parameters["cutoff"] = EffectParameter("Cutoff", 0.049f, 20.0f, 20000.0f, 1000.0f, "Hz");
        parameters["resonance"] = EffectParameter("Resonance", 0.0f, 0.0f, 1.0f, 0.0f, "");
        parameters["mix"] = EffectParameter("Mix", 1.0f, 0.0f, 1.0f, 1.0f, "%");
        parameters["type"] = EffectParameter("Type", 0.0f, 0.0f, 3.0f, 0.0f, "");
    }

    void prepare(double sampleRate, int maxBlockSize) override {
        currentSampleRate = sampleRate;

        juce::dsp::ProcessSpec spec;
        spec.sampleRate = sampleRate;
        spec.maximumBlockSize = static_cast<juce::uint32>(maxBlockSize);
        spec.numChannels = 1;

        ladderFilter.prepare(spec);
        dryWetMixer.prepare(spec);

        updateParameters();
    }

    bool isActive() const override { return mix > 1e-3f; }
    void ensureEngaged() override { if (mix < 1e-3f) mix = 1.0f; }

    void process(juce::AudioBuffer<float>& buffer) override {
        if (!enabled || bypass) return;

        juce::dsp::AudioBlock<float> block(buffer);

        dryWetMixer.pushDrySamples(block);

        juce::dsp::ProcessContextReplacing<float> context(block);
        ladderFilter.process(context);

        dryWetMixer.mixWetSamples(block);
    }

    void reset() override {
        ladderFilter.reset();
        dryWetMixer.reset();
    }

    void updateParameters() override {
        parameters["cutoff"].setDenormalized(cutoff);
        parameters["resonance"].value = resonance;
        parameters["mix"].value = mix;
        parameters["type"].setDenormalized(static_cast<float>(filterType));

        ladderFilter.setCutoffFrequencyHz(cutoff);
        ladderFilter.setResonance(resonance);
        dryWetMixer.setWetMixProportion(mix);

        // Map type integer to LadderFilter mode
        switch (filterType) {
            case 0: ladderFilter.setMode(juce::dsp::LadderFilterMode::LPF12); break;
            case 1: ladderFilter.setMode(juce::dsp::LadderFilterMode::HPF12); break;
            case 2: ladderFilter.setMode(juce::dsp::LadderFilterMode::BPF12); break;
            case 3: ladderFilter.setMode(juce::dsp::LadderFilterMode::LPF24); break;
            default: ladderFilter.setMode(juce::dsp::LadderFilterMode::LPF12); break;
        }
    }

    void saveState(juce::XmlElement* xml) override {
        xml->setAttribute("cutoff", parameters["cutoff"].value);
        xml->setAttribute("resonance", parameters["resonance"].value);
        xml->setAttribute("mix", parameters["mix"].value);
        xml->setAttribute("type", parameters["type"].value);
        xml->setAttribute("bypass", bypass);
    }

    void loadState(juce::XmlElement* xml) override {
        parameters["cutoff"].value = static_cast<float>(xml->getDoubleAttribute("cutoff", 0.049));
        parameters["resonance"].value = static_cast<float>(xml->getDoubleAttribute("resonance", 0.0));
        parameters["mix"].value = static_cast<float>(xml->getDoubleAttribute("mix", 1.0));
        parameters["type"].value = static_cast<float>(xml->getDoubleAttribute("type", 0.0));
        bypass = xml->getBoolAttribute("bypass", false);

        cutoff = parameters["cutoff"].getDenormalized();
        resonance = parameters["resonance"].value;
        mix = parameters["mix"].value;
        filterType = static_cast<int>(std::round(parameters["type"].getDenormalized()));

        updateParameters();
    }
};
