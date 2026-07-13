#pragma once

#include "../EffectSystem.h"
#include <juce_dsp/juce_dsp.h>
#include <signalsmith-stretch.h>
#include <cmath>
#include <vector>
#include <cstring>

// Studio-grade pitch shift using Signalsmith Stretch spectral processing.
// Far cleaner than granular synthesis — preserves formants, fewer artifacts.
class PitchShiftEffect : public AudioEffect {
private:
    signalsmith::stretch::SignalsmithStretch<float> stretcher;

    double currentSampleRate = 44100.0;
    float pitchRatio = 1.0f;
    float totalSemitonesValue = 0.0f;
    bool stretcherConfigured = false;

    // Internal I/O buffers for stretcher
    std::vector<float> inputBuffer;
    std::vector<float> outputBuffer;

public:
    PitchShiftEffect() {
        type = EffectType::PitchShift;
        name = "Pitch";

        parameters["pitchShift"] = EffectParameter("Pitch Shift", 0.5f, -24.0f, 24.0f, 0.0f, "semitones");
        parameters["fineTune"] = EffectParameter("Fine Tune", 0.5f, -100.0f, 100.0f, 0.0f, "cents");
        parameters["mix"] = EffectParameter("Mix", 1.0f, 0.0f, 1.0f, 1.0f, "%");
        parameters["formantPreserve"] = EffectParameter("Formant", 0.0f, 0.0f, 1.0f, 0.0f, "");

        semitones = 0.0f;
        formantPreserve = 0.0f;
    }

    void prepare(double sampleRate, int maxBlockSize) override {
        currentSampleRate = sampleRate;

        // Configure stretcher: 1 channel, default quality preset
        stretcher.presetDefault(1, static_cast<float>(sampleRate));
        stretcherConfigured = true;

        // Allocate I/O buffers
        inputBuffer.resize(maxBlockSize, 0.0f);
        outputBuffer.resize(maxBlockSize, 0.0f);

        updateParameters();
    }

    bool isActive() const override { return semitones > 0.01f || semitones < -0.01f; }

    // Signalsmith delays output by analysis+synthesis latency. The live preview
    // renders this many extra (silent) samples and trims the leading delay so the
    // pitched preview aligns with the clip (no leading-silence gap).
    int latencySamples() const override {
        return stretcherConfigured ? (stretcher.inputLatency() + stretcher.outputLatency()) : 0;
    }

    void process(juce::AudioBuffer<float>& buffer) override {
        if (!enabled || bypass || !stretcherConfigured) return;

        // No pitch change — pass through untouched
        if (std::abs(pitchRatio - 1.0f) < 0.0001f) return;

        const int numSamples = buffer.getNumSamples();
        auto* data = buffer.getWritePointer(0);

        // Ensure buffers are large enough
        if (static_cast<int>(inputBuffer.size()) < numSamples) {
            inputBuffer.resize(numSamples, 0.0f);
            outputBuffer.resize(numSamples, 0.0f);
        }

        // Copy input
        std::memcpy(inputBuffer.data(), data, sizeof(float) * numSamples);
        std::memset(outputBuffer.data(), 0, sizeof(float) * numSamples);

        // Signalsmith Stretch expects inputs[channel][sample] and outputs[channel][sample]
        float* inPtrs[1] = { inputBuffer.data() };
        float* outPtrs[1] = { outputBuffer.data() };

        // For pitch-shift-only (no time stretch), input and output sample counts are equal
        stretcher.process(inPtrs, numSamples, outPtrs, numSamples);

        // Apply wet/dry mix
        float mixAmount = parameters["mix"].value;
        for (int i = 0; i < numSamples; ++i) {
            data[i] = data[i] * (1.0f - mixAmount) + outputBuffer[i] * mixAmount;
        }
    }

    void reset() override {
        if (stretcherConfigured) {
            stretcher.reset();
        }
    }

    void updateParameters() override {
        // Sync public member to parameters map
        parameters["pitchShift"].setDenormalized(semitones);
        parameters["formantPreserve"].value = formantPreserve;

        float semitonesValue = parameters["pitchShift"].getDenormalized();
        float cents = parameters["fineTune"].getDenormalized();

        totalSemitonesValue = semitonesValue + (cents / 100.0f);
        pitchRatio = std::pow(2.0f, totalSemitonesValue / 12.0f);

        // Wider range supported by spectral processing
        pitchRatio = juce::jlimit(0.25f, 4.0f, pitchRatio);

        if (stretcherConfigured) {
            // Set pitch on stretcher
            stretcher.setTransposeSemitones(totalSemitonesValue);

            // Formant preservation
            float formant = parameters["formantPreserve"].value;
            if (formant > 0.01f) {
                // Compensate formants by shifting them back proportionally
                stretcher.setFormantFactor(1.0f / pitchRatio, true);
            } else {
                stretcher.setFormantFactor(1.0f, false);
            }
        }
    }

    // Convenience methods
    void setPitchShift(float st) {
        parameters["pitchShift"].setDenormalized(st);
        updateParameters();
    }

    void setFineTune(float cents) {
        parameters["fineTune"].setDenormalized(cents);
        updateParameters();
    }

    void setMix(float value) {
        parameters["mix"].value = juce::jlimit(0.0f, 1.0f, value);
        updateParameters();
    }

    void setFormantPreserve(float value) {
        parameters["formantPreserve"].value = juce::jlimit(0.0f, 1.0f, value);
        updateParameters();
    }

    float getPitchShiftSemitones() const {
        auto it = parameters.find("pitchShift");
        if (it != parameters.end()) {
            return it->second.getDenormalized();
        }
        return 0.0f;
    }

    float getPitchRatio() const {
        return pitchRatio;
    }

    // Persistence
    void saveState(juce::XmlElement* xml) override {
        xml->setAttribute("pitchShift", parameters["pitchShift"].value);
        xml->setAttribute("fineTune", parameters["fineTune"].value);
        xml->setAttribute("mix", parameters["mix"].value);
        xml->setAttribute("formantPreserve", parameters["formantPreserve"].value);
        xml->setAttribute("bypass", bypass);
    }

    void loadState(juce::XmlElement* xml) override {
        parameters["pitchShift"].value = static_cast<float>(xml->getDoubleAttribute("pitchShift", 0.5));
        parameters["fineTune"].value = static_cast<float>(xml->getDoubleAttribute("fineTune", 0.5));
        parameters["mix"].value = static_cast<float>(xml->getDoubleAttribute("mix", 1.0));
        parameters["formantPreserve"].value = static_cast<float>(xml->getDoubleAttribute("formantPreserve", 0.0));
        bypass = xml->getBoolAttribute("bypass", false);

        // Sync loaded params into the public members (used by the UI/effectsJson);
        // otherwise updateParameters() overwrites them with defaults on reopen.
        semitones       = parameters["pitchShift"].getDenormalized();
        formantPreserve = parameters["formantPreserve"].value;

        updateParameters();
    }

    // Public member access for editor
    float semitones = 0.0f;
    float formantPreserve = 0.0f;
};
