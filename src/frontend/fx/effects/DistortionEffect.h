#pragma once

#include "../EffectSystem.h"
#include <juce_dsp/juce_dsp.h>
#include <cmath>

// Studio-grade distortion/saturation with 2x oversampling for alias-free processing.
// Three modes: Soft Clip (tanh), Hard Clip, and Tape Saturation.
class DistortionEffect : public AudioEffect {
private:
    juce::dsp::Oversampling<float> oversampling;
    juce::dsp::StateVariableTPTFilter<float> toneFilter;
    juce::dsp::DryWetMixer<float> dryWetMixer;
    double currentSampleRate = 44100.0;

public:
    // Public members for editor binding
    float drive = 0.3f;         // 0.0 to 1.0
    float tone = 4000.0f;       // Hz, 200 to 12000
    float mix = 0.5f;           // 0.0 to 1.0
    int distortionType = 0;     // 0=Soft Clip, 1=Hard Clip, 2=Tape

    DistortionEffect()
        : oversampling(1, 1, juce::dsp::Oversampling<float>::filterHalfBandPolyphaseIIR) {
        type = EffectType::Distortion;
        name = "Distortion";

        parameters["drive"] = EffectParameter("Drive", 0.3f, 0.0f, 1.0f, 0.3f, "");
        parameters["tone"] = EffectParameter("Tone", 0.322f, 200.0f, 12000.0f, 4000.0f, "Hz");
        parameters["mix"] = EffectParameter("Mix", 0.5f, 0.0f, 1.0f, 0.5f, "%");
        parameters["type"] = EffectParameter("Type", 0.0f, 0.0f, 2.0f, 0.0f, "");
    }

    void prepare(double sampleRate, int maxBlockSize) override {
        currentSampleRate = sampleRate;

        juce::dsp::ProcessSpec spec;
        spec.sampleRate = sampleRate;
        spec.maximumBlockSize = static_cast<juce::uint32>(maxBlockSize);
        spec.numChannels = 1;

        oversampling.initProcessing(static_cast<size_t>(maxBlockSize));
        toneFilter.prepare(spec);
        toneFilter.setType(juce::dsp::StateVariableTPTFilterType::lowpass);
        dryWetMixer.prepare(spec);

        updateParameters();
    }

    bool isActive() const override { return mix > 1e-3f; }

    // Auto-engage: a dropdown character slider (Tone/Type, or Drive from 0) should make
    // distortion audible immediately. Bring up mix + drive only if they're still ~0.
    void ensureEngaged() override {
        if (mix < 1e-3f)   mix = 0.5f;
        if (drive < 1e-3f) drive = 0.3f;
    }

    void process(juce::AudioBuffer<float>& buffer) override {
        if (!enabled || bypass) return;

        juce::dsp::AudioBlock<float> block(buffer);

        // Push dry signal
        dryWetMixer.pushDrySamples(block);

        // Upsample for alias-free distortion
        auto oversampledBlock = oversampling.processSamplesUp(block);

        // Apply drive and waveshaping
        float gainAmount = 1.0f + drive * 29.0f; // 1x to 30x gain
        int currentType = distortionType;

        for (size_t ch = 0; ch < oversampledBlock.getNumChannels(); ++ch) {
            auto* data = oversampledBlock.getChannelPointer(ch);
            for (size_t i = 0; i < oversampledBlock.getNumSamples(); ++i) {
                float x = data[i] * gainAmount;
                switch (currentType) {
                    case 0: // Soft clip (tanh)
                        data[i] = std::tanh(x);
                        break;
                    case 1: // Hard clip
                        data[i] = juce::jlimit(-1.0f, 1.0f, x);
                        break;
                    case 2: // Tape saturation (asymmetric soft clip)
                        data[i] = x / (1.0f + std::abs(x));
                        break;
                    default:
                        data[i] = std::tanh(x);
                        break;
                }
            }
        }

        // Downsample back
        oversampling.processSamplesDown(block);

        // Apply tone filter (post-distortion lowpass)
        juce::dsp::ProcessContextReplacing<float> context(block);
        toneFilter.process(context);

        // Mix wet/dry
        dryWetMixer.mixWetSamples(block);
    }

    void reset() override {
        oversampling.reset();
        toneFilter.reset();
        dryWetMixer.reset();
    }

    void updateParameters() override {
        parameters["drive"].value = drive;
        parameters["tone"].setDenormalized(tone);
        parameters["mix"].value = mix;
        parameters["type"].setDenormalized(static_cast<float>(distortionType));

        toneFilter.setCutoffFrequency(tone);
        dryWetMixer.setWetMixProportion(mix);
    }

    void saveState(juce::XmlElement* xml) override {
        xml->setAttribute("drive", parameters["drive"].value);
        xml->setAttribute("tone", parameters["tone"].value);
        xml->setAttribute("mix", parameters["mix"].value);
        xml->setAttribute("type", parameters["type"].value);
        xml->setAttribute("bypass", bypass);
    }

    void loadState(juce::XmlElement* xml) override {
        parameters["drive"].value = static_cast<float>(xml->getDoubleAttribute("drive", 0.3));
        parameters["tone"].value = static_cast<float>(xml->getDoubleAttribute("tone", 0.322));
        parameters["mix"].value = static_cast<float>(xml->getDoubleAttribute("mix", 0.5));
        parameters["type"].value = static_cast<float>(xml->getDoubleAttribute("type", 0.0));
        bypass = xml->getBoolAttribute("bypass", false);

        drive = parameters["drive"].value;
        tone = parameters["tone"].getDenormalized();
        mix = parameters["mix"].value;
        distortionType = static_cast<int>(std::round(parameters["type"].getDenormalized()));

        updateParameters();
    }
};
