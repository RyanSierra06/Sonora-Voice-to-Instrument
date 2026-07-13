#pragma once

#include "../EffectSystem.h"
#include <juce_dsp/juce_dsp.h>

// Studio-grade 3-band parametric EQ with low shelf, mid peak, and high shelf.
// Uses JUCE IIR filters for clean, musical tone shaping.
class EqualizerEffect : public AudioEffect {
private:
    juce::dsp::IIR::Filter<float> lowFilter;
    juce::dsp::IIR::Filter<float> midFilter;
    juce::dsp::IIR::Filter<float> highFilter;
    juce::dsp::Gain<float> outputGainDSP;
    double currentSampleRate = 44100.0;

public:
    // Public members for editor binding
    float lowGain = 0.0f;       // dB, -12 to 12
    float lowFreq = 100.0f;     // Hz, 20 to 500
    float midGain = 0.0f;       // dB, -12 to 12
    float midFreq = 1000.0f;    // Hz, 200 to 8000
    float midQ = 1.0f;          // 0.1 to 10
    float highGain = 0.0f;      // dB, -12 to 12
    float highFreq = 5000.0f;   // Hz, 2000 to 20000 (default lowered so a treble boost/cut

                                // bites into real energy and visibly changes the waveform)
    float outputGain = 0.0f;    // dB, -12 to 12

    EqualizerEffect() {
        type = EffectType::Equalizer;
        name = "Equalizer";

        parameters["lowGain"] = EffectParameter("Low Gain", 0.5f, -12.0f, 12.0f, 0.0f, "dB");
        parameters["lowFreq"] = EffectParameter("Low Freq", 0.167f, 20.0f, 500.0f, 100.0f, "Hz");
        parameters["midGain"] = EffectParameter("Mid Gain", 0.5f, -12.0f, 12.0f, 0.0f, "dB");
        parameters["midFreq"] = EffectParameter("Mid Freq", 0.103f, 200.0f, 8000.0f, 1000.0f, "Hz");
        parameters["midQ"] = EffectParameter("Mid Q", 0.091f, 0.1f, 10.0f, 1.0f, "");
        parameters["highGain"] = EffectParameter("High Gain", 0.5f, -12.0f, 12.0f, 0.0f, "dB");
        parameters["highFreq"] = EffectParameter("High Freq", 0.1667f, 2000.0f, 20000.0f, 5000.0f, "Hz");
        parameters["outputGain"] = EffectParameter("Output", 0.5f, -12.0f, 12.0f, 0.0f, "dB");
    }

    void prepare(double sampleRate, int maxBlockSize) override {
        currentSampleRate = sampleRate;

        juce::dsp::ProcessSpec spec;
        spec.sampleRate = sampleRate;
        spec.maximumBlockSize = static_cast<juce::uint32>(maxBlockSize);
        spec.numChannels = 1;

        lowFilter.prepare(spec);
        midFilter.prepare(spec);
        highFilter.prepare(spec);
        outputGainDSP.prepare(spec);

        updateParameters();
    }

    bool isActive() const override {
        return lowGain != 0.0f || midGain != 0.0f || highGain != 0.0f || outputGain != 0.0f;
    }

    void process(juce::AudioBuffer<float>& buffer) override {
        if (!enabled || bypass) return;

        juce::dsp::AudioBlock<float> block(buffer);
        juce::dsp::ProcessContextReplacing<float> context(block);

        lowFilter.process(context);
        midFilter.process(context);
        highFilter.process(context);
        outputGainDSP.process(context);
    }

    void reset() override {
        lowFilter.reset();
        midFilter.reset();
        highFilter.reset();
        outputGainDSP.reset();
    }

    void updateParameters() override {
        parameters["lowGain"].setDenormalized(lowGain);
        parameters["lowFreq"].setDenormalized(lowFreq);
        parameters["midGain"].setDenormalized(midGain);
        parameters["midFreq"].setDenormalized(midFreq);
        parameters["midQ"].setDenormalized(midQ);
        parameters["highGain"].setDenormalized(highGain);
        parameters["highFreq"].setDenormalized(highFreq);
        parameters["outputGain"].setDenormalized(outputGain);

        // Recalculate filter coefficients
        *lowFilter.coefficients = *juce::dsp::IIR::Coefficients<float>::makeLowShelf(
            currentSampleRate, lowFreq, 0.707f, juce::Decibels::decibelsToGain(lowGain));

        *midFilter.coefficients = *juce::dsp::IIR::Coefficients<float>::makePeakFilter(
            currentSampleRate, midFreq, midQ, juce::Decibels::decibelsToGain(midGain));

        *highFilter.coefficients = *juce::dsp::IIR::Coefficients<float>::makeHighShelf(
            currentSampleRate, highFreq, 0.707f, juce::Decibels::decibelsToGain(highGain));

        outputGainDSP.setGainDecibels(outputGain);
    }

    void saveState(juce::XmlElement* xml) override {
        xml->setAttribute("lowGain", parameters["lowGain"].value);
        xml->setAttribute("lowFreq", parameters["lowFreq"].value);
        xml->setAttribute("midGain", parameters["midGain"].value);
        xml->setAttribute("midFreq", parameters["midFreq"].value);
        xml->setAttribute("midQ", parameters["midQ"].value);
        xml->setAttribute("highGain", parameters["highGain"].value);
        xml->setAttribute("highFreq", parameters["highFreq"].value);
        xml->setAttribute("outputGain", parameters["outputGain"].value);
        xml->setAttribute("bypass", bypass);
    }

    void loadState(juce::XmlElement* xml) override {
        parameters["lowGain"].value = static_cast<float>(xml->getDoubleAttribute("lowGain", 0.5));
        parameters["lowFreq"].value = static_cast<float>(xml->getDoubleAttribute("lowFreq", 0.167));
        parameters["midGain"].value = static_cast<float>(xml->getDoubleAttribute("midGain", 0.5));
        parameters["midFreq"].value = static_cast<float>(xml->getDoubleAttribute("midFreq", 0.103));
        parameters["midQ"].value = static_cast<float>(xml->getDoubleAttribute("midQ", 0.091));
        parameters["highGain"].value = static_cast<float>(xml->getDoubleAttribute("highGain", 0.5));
        parameters["highFreq"].value = static_cast<float>(xml->getDoubleAttribute("highFreq", 0.333));
        parameters["outputGain"].value = static_cast<float>(xml->getDoubleAttribute("outputGain", 0.5));
        bypass = xml->getBoolAttribute("bypass", false);

        lowGain = parameters["lowGain"].getDenormalized();
        lowFreq = parameters["lowFreq"].getDenormalized();
        midGain = parameters["midGain"].getDenormalized();
        midFreq = parameters["midFreq"].getDenormalized();
        midQ = parameters["midQ"].getDenormalized();
        highGain = parameters["highGain"].getDenormalized();
        highFreq = parameters["highFreq"].getDenormalized();
        outputGain = parameters["outputGain"].getDenormalized();

        updateParameters();
    }
};
