#pragma once

#include "../EffectSystem.h"
#include <juce_dsp/juce_dsp.h>
#include <signalsmith-dsp/delay.h>
#include <cmath>

// Studio-grade delay effect using Signalsmith's high-quality interpolated delay line,
// with feedback path filtering and LFO modulation for analog warmth.
class DelayEffect : public AudioEffect {
private:
    // Signalsmith delay with cubic interpolation (much cleaner than JUCE's linear)
    signalsmith::delay::Delay<float, signalsmith::delay::InterpolatorCubic> ssDelay;

    juce::dsp::DryWetMixer<float> dryWetMixer;
    juce::dsp::StateVariableTPTFilter<float> feedbackFilter;

    double currentSampleRate = 44100.0;
    float feedback = 0.5f;
    float delaySamplesF = 22050.0f;  // Default 0.5s at 44.1kHz

    // LFO for delay time modulation
    double lfoPhase = 0.0;
    float lfoRateHz = 0.5f;
    float lfoDepthSamples = 0.0f;

    // Filter state
    float filterCutoffHz = 4000.0f;

public:
    DelayEffect() {
        type = EffectType::Delay;
        name = "Delay";

        // Core parameters (backward compatible)
        parameters["time"] = EffectParameter("Time", 0.25f, 0.001f, 2.0f, 0.5f, "s");
        parameters["feedback"] = EffectParameter("Feedback", 0.5f, 0.0f, 0.95f, 0.5f, "%");
        parameters["mix"] = EffectParameter("Mix", 0.0f, 0.0f, 1.0f, 0.0f, "%");

        // New studio parameters
        parameters["filterCutoff"] = EffectParameter("Filter Cutoff", 0.5f, 200.0f, 12000.0f, 4000.0f, "Hz");
        parameters["modDepth"] = EffectParameter("Mod Depth", 0.0f, 0.0f, 1.0f, 0.0f, "%");
        parameters["modRate"] = EffectParameter("Mod Rate", 0.25f, 0.1f, 5.0f, 0.5f, "Hz");

        // Sync public members — 0% mix means no delay is heard (pass-through)
        delayTimeMs = 500.0f;
        feedbackAmount = 0.5f;
        mix = 0.0f;
        filterCutoff = 4000.0f;
        modDepth = 0.0f;
        modRate = 0.5f;
    }

    void prepare(double sampleRate, int maxBlockSize) override {
        currentSampleRate = sampleRate;

        // Signalsmith delay: 2 seconds + modulation headroom
        int maxDelaySamples = static_cast<int>(sampleRate * 2.0) + 512;
        ssDelay.resize(maxDelaySamples);
        ssDelay.reset();

        juce::dsp::ProcessSpec spec;
        spec.sampleRate = sampleRate;
        spec.maximumBlockSize = static_cast<juce::uint32>(maxBlockSize);
        spec.numChannels = 1;

        dryWetMixer.prepare(spec);

        // Feedback filter (SVF for precise cutoff control)
        feedbackFilter.prepare(spec);
        feedbackFilter.setType(juce::dsp::StateVariableTPTFilterType::lowpass);

        lfoPhase = 0.0;
        updateParameters();
    }

    bool isActive() const override { return mix > 1e-3f; }
    void ensureEngaged() override { if (mix < 1e-3f) mix = 0.35f; }

    void process(juce::AudioBuffer<float>& buffer) override {
        if (!enabled || bypass) return;

        const int numSamples = buffer.getNumSamples();

        // Push dry samples to mixer
        juce::dsp::AudioBlock<float> block(buffer);
        dryWetMixer.pushDrySamples(block);

        auto* data = buffer.getWritePointer(0);
        for (int i = 0; i < numSamples; ++i) {
            // Calculate modulated delay time
            float lfoValue = static_cast<float>(std::sin(lfoPhase * 2.0 * M_PI));
            float modulatedDelay = delaySamplesF + lfoValue * lfoDepthSamples;
            modulatedDelay = std::max(1.0f, modulatedDelay);

            // Advance LFO
            lfoPhase += lfoRateHz / currentSampleRate;
            if (lfoPhase >= 1.0) lfoPhase -= 1.0;

            // Read from Signalsmith delay (cubic interpolation)
            float delayed = ssDelay.read(modulatedDelay);

            // Filter the feedback signal (lowpass for analog-style darkening)
            float filtered = feedbackFilter.processSample(0, delayed);

            // Write input + filtered feedback into delay line
            float input = data[i];
            ssDelay.write(input + filtered * feedback);

            // Output is the delayed signal (dry mixing handled by DryWetMixer)
            data[i] = delayed;
        }

        // Mix wet samples back with dry
        dryWetMixer.mixWetSamples(block);
    }

    void reset() override {
        ssDelay.reset();
        dryWetMixer.reset();
        feedbackFilter.reset();
        lfoPhase = 0.0;
    }

    void updateParameters() override {
        // Sync public members to parameters map
        parameters["time"].setDenormalized(delayTimeMs / 1000.0f);
        parameters["feedback"].value = feedbackAmount;
        parameters["mix"].value = mix;
        parameters["filterCutoff"].setDenormalized(filterCutoff);
        parameters["modDepth"].value = modDepth;
        parameters["modRate"].setDenormalized(modRate);

        // Update delay time in samples
        float timeSeconds = parameters["time"].getDenormalized();
        delaySamplesF = static_cast<float>(timeSeconds * currentSampleRate);

        // Update feedback (0.0 to 0.95)
        feedback = parameters["feedback"].value;

        // Update dry/wet mix
        dryWetMixer.setWetMixProportion(parameters["mix"].value);

        // Update feedback filter
        filterCutoffHz = parameters["filterCutoff"].getDenormalized();
        feedbackFilter.setCutoffFrequency(filterCutoffHz);

        // Update LFO
        lfoRateHz = parameters["modRate"].getDenormalized();
        float depth = parameters["modDepth"].value;
        lfoDepthSamples = depth * static_cast<float>(currentSampleRate) * 0.003f; // max 3ms
    }

    // Convenience methods for parameter access
    void setTime(float timeInSeconds) {
        parameters["time"].setDenormalized(timeInSeconds);
        updateParameters();
    }

    void setFeedback(float value) {
        parameters["feedback"].value = juce::jlimit(0.0f, 0.95f, value);
        updateParameters();
    }

    void setMix(float value) {
        parameters["mix"].value = juce::jlimit(0.0f, 1.0f, value);
        updateParameters();
    }

    void setFilterCutoff(float value) {
        parameters["filterCutoff"].setDenormalized(juce::jlimit(200.0f, 12000.0f, value));
        updateParameters();
    }

    void setModDepth(float value) {
        parameters["modDepth"].value = juce::jlimit(0.0f, 1.0f, value);
        updateParameters();
    }

    void setModRate(float value) {
        parameters["modRate"].setDenormalized(juce::jlimit(0.1f, 5.0f, value));
        updateParameters();
    }

    // Get delay time in milliseconds (for display)
    float getDelayTimeMs() const {
        auto it = parameters.find("time");
        if (it != parameters.end()) {
            return it->second.getDenormalized() * 1000.0f;
        }
        return 500.0f;
    }

    // Persistence
    void saveState(juce::XmlElement* xml) override {
        xml->setAttribute("time", parameters["time"].value);
        xml->setAttribute("feedback", parameters["feedback"].value);
        xml->setAttribute("mix", parameters["mix"].value);
        xml->setAttribute("filterCutoff", parameters["filterCutoff"].value);
        xml->setAttribute("modDepth", parameters["modDepth"].value);
        xml->setAttribute("modRate", parameters["modRate"].value);
        xml->setAttribute("bypass", bypass);
    }

    void loadState(juce::XmlElement* xml) override {
        parameters["time"].value = static_cast<float>(xml->getDoubleAttribute("time", 0.25));
        parameters["feedback"].value = static_cast<float>(xml->getDoubleAttribute("feedback", 0.5));
        parameters["mix"].value = static_cast<float>(xml->getDoubleAttribute("mix", 0.3));

        // New params with backward-compatible defaults
        parameters["filterCutoff"].value = static_cast<float>(xml->getDoubleAttribute("filterCutoff", 0.5));
        parameters["modDepth"].value = static_cast<float>(xml->getDoubleAttribute("modDepth", 0.0));
        parameters["modRate"].value = static_cast<float>(xml->getDoubleAttribute("modRate", 0.25));
        bypass = xml->getBoolAttribute("bypass", false);

        // Sync loaded params into the public members (used by the UI/effectsJson);
        // otherwise updateParameters() overwrites them with defaults on reopen.
        delayTimeMs    = parameters["time"].getDenormalized() * 1000.0f;
        feedbackAmount = parameters["feedback"].value;
        mix            = parameters["mix"].value;
        filterCutoff   = parameters["filterCutoff"].getDenormalized();
        modDepth       = parameters["modDepth"].value;
        modRate        = parameters["modRate"].getDenormalized();

        updateParameters();
    }

    // Public member access for editor (convenience)
    float delayTimeMs = 500.0f;
    float feedbackAmount = 0.5f;
    float mix = 0.0f;
    float filterCutoff = 4000.0f;
    float modDepth = 0.0f;
    float modRate = 0.5f;
};
