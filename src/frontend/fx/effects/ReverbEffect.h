#pragma once

#include "../EffectSystem.h"
#include <juce_dsp/juce_dsp.h>
#include <signalsmith-dsp/delay.h>
#include <cmath>
#include <vector>

// Studio-grade plate reverb using the Dattorro algorithm (JAES 1997)
// built on Signalsmith's high-quality delay lines.
// Produces lush, smooth reverb far superior to Freeverb/Schroeder.
class ReverbEffect : public AudioEffect {
private:
    // Dattorro plate reverb implementation
    struct DattorroPlate {
        double sampleRate = 44100.0;

        // Classic Dattorro delay times at 29761 Hz reference rate
        // We scale these to the actual sample rate
        static constexpr double REF_RATE = 29761.0;

        // Input diffuser delay lengths (reference rate)
        static constexpr int REF_DIFF1 = 142;
        static constexpr int REF_DIFF2 = 107;
        static constexpr int REF_DIFF3 = 379;
        static constexpr int REF_DIFF4 = 277;

        // Tank allpass delay lengths
        static constexpr int REF_TANK_AP_L = 672;
        static constexpr int REF_TANK_AP_R = 908;

        // Tank delay lengths
        static constexpr int REF_TANK_DELAY_L = 4453;
        static constexpr int REF_TANK_DELAY_R = 4217;

        // Output tap positions (from tank delays)
        static constexpr int REF_TAP1 = 266;
        static constexpr int REF_TAP2 = 2974;
        static constexpr int REF_TAP3 = 1913;
        static constexpr int REF_TAP4 = 1996;
        static constexpr int REF_TAP5 = 1990;
        static constexpr int REF_TAP6 = 187;
        static constexpr int REF_TAP7 = 1066;

        int scaleDelay(int refSamples) const {
            return std::max(1, static_cast<int>(refSamples * sampleRate / REF_RATE));
        }

        // Allpass diffuser using Signalsmith delay. All reads are at INTEGER delays
        // (delaySamples, and the modulated allpass casts its LFO offset to int), so
        // InterpolatorNearest returns the exact same sample a cubic interpolator would
        // at an integer position — far cheaper, bit-identical. Cubic at integer D reads
        // buffer[-D-1]; nearest reads buffer[-D]; so we read at (delaySamples + 1) to
        // match the previous output exactly.
        struct Allpass {
            signalsmith::delay::Delay<float, signalsmith::delay::InterpolatorNearest> delay;
            int delaySamples = 0;
            float coeff = 0.7f;

            void resize(int maxSamples) {
                delay.resize(maxSamples + 16);
                delay.reset();
            }

            float process(float input) {
                float delayed = delay.read(static_cast<float>(delaySamples + 1));
                float v = input - coeff * delayed;
                delay.write(v);
                return delayed + coeff * v;
            }

            void reset() { delay.reset(); }
        };

        // Pre-delay
        signalsmith::delay::Delay<float, signalsmith::delay::InterpolatorLinear> preDelayLine;
        int preDelaySamples = 0;

        // Input diffusion chain (4 allpass stages)
        Allpass inputDiffusers[4];

        // Tank halves
        struct TankHalf {
            Allpass modAllpass;

            // Nearest interpolator: tankDelaySamples and the output taps are all integer
            // positions, so this is bit-identical to cubic at integer reads (read at +1
            // to match cubic's buffer[-D-1]). Much cheaper per sample.
            signalsmith::delay::Delay<float, signalsmith::delay::InterpolatorNearest> tankDelay;
            int tankDelaySamples = 0;
            float dampZ1 = 0.0f;       // one-pole LP state for high damping
            float dampHiCoeff = 0.5f;   // high-frequency damping coefficient
            float dampLoZ1 = 0.0f;      // one-pole HP state for low damping
            float dampLoCoeff = 0.0f;   // low-frequency damping coefficient

            void reset() {
                modAllpass.reset();
                tankDelay.reset();
                dampZ1 = 0.0f;
                dampLoZ1 = 0.0f;
            }
        };

        TankHalf tankL, tankR;

        // Tank cross-feedback state
        float tankLOut = 0.0f;
        float tankROut = 0.0f;

        // Modulation LFOs (quadrature for stereo decorrelation). The sine is read from
        // a shared lookup table indexed by the exact double phase accumulator instead of
        // calling std::sin() twice per sample — far cheaper, no oscillator drift, and the
        // tiny phase quantization is inaudible (the LFO is integer-quantized downstream).
        double lfoPhaseL = 0.0;
        double lfoPhaseR = 0.25;
        float lfoRate = 0.7f;
        float lfoDepth = 8.0f;
        static constexpr int kLfoTableSize = 4096;  // power of two -> mask wrap
        const float* lfoTable = nullptr;            // shared sine LUT, set in prepare()

        static const float* sineLut() {
            static const std::vector<float> lut = [] {
                std::vector<float> v(kLfoTableSize);
                for (int i = 0; i < kLfoTableSize; ++i)
                    v[(size_t)i] = static_cast<float>(std::sin(2.0 * M_PI * i / kLfoTableSize));
                return v;
            }();
            return lut.data();
        }

        // Parameters
        float decay = 0.5f;
        float diffusionCoeff = 0.7f;

        // Scaled tap positions
        int tap1 = 0, tap2 = 0, tap3 = 0, tap4 = 0, tap5 = 0, tap6 = 0, tap7 = 0;

        void prepare(double sr) {
            sampleRate = sr;

            // Pre-delay: up to 100ms
            int maxPreDelay = static_cast<int>(sr * 0.1) + 16;
            preDelayLine.resize(maxPreDelay);
            preDelayLine.reset();

            // Input diffusers
            int diffSizes[4] = { scaleDelay(REF_DIFF1), scaleDelay(REF_DIFF2),
                                 scaleDelay(REF_DIFF3), scaleDelay(REF_DIFF4) };
            for (int i = 0; i < 4; ++i) {
                inputDiffusers[i].delaySamples = diffSizes[i];
                inputDiffusers[i].resize(diffSizes[i] + 64);
            }

            // Left tank
            tankL.modAllpass.delaySamples = scaleDelay(REF_TANK_AP_L);
            tankL.modAllpass.resize(scaleDelay(REF_TANK_AP_L) + 64);
            tankL.tankDelaySamples = scaleDelay(REF_TANK_DELAY_L);
            tankL.tankDelay.resize(scaleDelay(REF_TANK_DELAY_L) + 64);

            // Right tank
            tankR.modAllpass.delaySamples = scaleDelay(REF_TANK_AP_R);
            tankR.modAllpass.resize(scaleDelay(REF_TANK_AP_R) + 64);
            tankR.tankDelaySamples = scaleDelay(REF_TANK_DELAY_R);
            tankR.tankDelay.resize(scaleDelay(REF_TANK_DELAY_R) + 64);

            // Output taps
            tap1 = scaleDelay(REF_TAP1);
            tap2 = scaleDelay(REF_TAP2);
            tap3 = scaleDelay(REF_TAP3);
            tap4 = scaleDelay(REF_TAP4);
            tap5 = scaleDelay(REF_TAP5);
            tap6 = scaleDelay(REF_TAP6);
            tap7 = scaleDelay(REF_TAP7);

            tankLOut = 0.0f;
            tankROut = 0.0f;
            lfoPhaseL = 0.0;
            lfoPhaseR = 0.25;
            lfoTable = sineLut();
        }

        float process(float input) {
            // Pre-delay
            preDelayLine.write(input);
            float preDelayed = preDelayLine.read(static_cast<float>(preDelaySamples));

            // Input diffusion: 4 cascaded allpass stages
            float diffused = preDelayed;
            for (int i = 0; i < 4; ++i) {
                inputDiffusers[i].coeff = (i < 2) ? diffusionCoeff : diffusionCoeff * 0.9f;
                diffused = inputDiffusers[i].process(diffused);
            }

            // Feed into tank with cross-feedback
            float tankLIn = diffused + tankROut * decay;
            float tankRIn = diffused + tankLOut * decay;

            // Left tank: modulated allpass → delay → damping
            {
                // Modulate allpass delay time
                int idxL = static_cast<int>(lfoPhaseL * kLfoTableSize) & (kLfoTableSize - 1);
                float lfoL = lfoTable[idxL];
                int baseDelay = tankL.modAllpass.delaySamples;
                tankL.modAllpass.delaySamples = baseDelay + static_cast<int>(lfoL * lfoDepth);

                float ap = tankL.modAllpass.process(tankLIn);
                tankL.modAllpass.delaySamples = baseDelay; // restore

                tankL.tankDelay.write(ap);
                float delayed = tankL.tankDelay.read(static_cast<float>(tankL.tankDelaySamples + 1));

                // High-frequency damping (one-pole lowpass)
                tankL.dampZ1 = delayed + tankL.dampHiCoeff * (tankL.dampZ1 - delayed);
                float damped = tankL.dampZ1;

                // Low-frequency damping (one-pole highpass)
                if (tankL.dampLoCoeff > 0.001f) {
                    float hpOut = damped - tankL.dampLoZ1;
                    tankL.dampLoZ1 += tankL.dampLoCoeff * (damped - tankL.dampLoZ1);
                    damped = hpOut;
                }

                tankLOut = damped * decay;
            }

            // Right tank: same structure
            {
                int idxR = static_cast<int>(lfoPhaseR * kLfoTableSize) & (kLfoTableSize - 1);
                float lfoR = lfoTable[idxR];
                int baseDelay = tankR.modAllpass.delaySamples;
                tankR.modAllpass.delaySamples = baseDelay + static_cast<int>(lfoR * lfoDepth);

                float ap = tankR.modAllpass.process(tankRIn);
                tankR.modAllpass.delaySamples = baseDelay;

                tankR.tankDelay.write(ap);
                float delayed = tankR.tankDelay.read(static_cast<float>(tankR.tankDelaySamples + 1));

                // High-frequency damping
                tankR.dampZ1 = delayed + tankR.dampHiCoeff * (tankR.dampZ1 - delayed);
                float damped = tankR.dampZ1;

                // Low-frequency damping
                if (tankR.dampLoCoeff > 0.001f) {
                    float hpOut = damped - tankR.dampLoZ1;
                    tankR.dampLoZ1 += tankR.dampLoCoeff * (damped - tankR.dampLoZ1);
                    damped = hpOut;
                }

                tankROut = damped * decay;
            }

            // Advance LFOs
            double lfoInc = lfoRate / sampleRate;
            lfoPhaseL += lfoInc;
            if (lfoPhaseL >= 1.0) lfoPhaseL -= 1.0;
            lfoPhaseR += lfoInc;
            if (lfoPhaseR >= 1.0) lfoPhaseR -= 1.0;

            // Output: sum of taps from both tank delays (mono sum for mono signal)
            float outL = tankL.tankDelay.read(static_cast<float>(tap1 + 1))
                       + tankL.tankDelay.read(static_cast<float>(tap2 + 1))
                       - tankR.tankDelay.read(static_cast<float>(tap3 + 1));
            float outR = tankR.tankDelay.read(static_cast<float>(tap4 + 1))
                       + tankR.tankDelay.read(static_cast<float>(tap5 + 1))
                       - tankL.tankDelay.read(static_cast<float>(tap6 + 1));

            return (outL + outR) * 0.3f; // Mono sum, scaled to prevent clipping
        }

        void reset() {
            preDelayLine.reset();
            for (auto& d : inputDiffusers) d.reset();
            tankL.reset();
            tankR.reset();
            tankLOut = 0.0f;
            tankROut = 0.0f;
            lfoPhaseL = 0.0;
            lfoPhaseR = 0.25;
        }
    };

    DattorroPlate plate;
    juce::dsp::DryWetMixer<float> dryWetMixer;
    double currentSampleRate = 44100.0;

public:
    ReverbEffect() {
        type = EffectType::Reverb;
        name = "Reverb";

        // Dattorro-appropriate parameters
        parameters["preDelay"] = EffectParameter("Pre-Delay", 0.0f, 0.0f, 100.0f, 0.0f, "ms");
        parameters["decayTime"] = EffectParameter("Decay", 0.5f, 0.0f, 1.0f, 0.5f, "");
        parameters["diffusion"] = EffectParameter("Diffusion", 0.7f, 0.0f, 1.0f, 0.7f, "");
        parameters["dampHigh"] = EffectParameter("High Damp", 0.5f, 0.0f, 1.0f, 0.5f, "");
        parameters["dampLow"] = EffectParameter("Low Damp", 0.0f, 0.0f, 1.0f, 0.0f, "");
        parameters["modulation"] = EffectParameter("Modulation", 0.3f, 0.0f, 1.0f, 0.3f, "");
        parameters["wetLevel"] = EffectParameter("Wet Level", 0.0f, 0.0f, 1.0f, 0.0f, "%");

        // Sync public members
        preDelayMs = 0.0f;
        decayTime = 0.5f;
        diffusion = 0.7f;
        dampHigh = 0.5f;
        dampLow = 0.0f;
        modulation = 0.3f;
        wetLevel = 0.0f;
    }

    void prepare(double sampleRate, int maxBlockSize) override {
        currentSampleRate = sampleRate;

        plate.prepare(sampleRate);

        juce::dsp::ProcessSpec spec;
        spec.sampleRate = sampleRate;
        spec.maximumBlockSize = static_cast<juce::uint32>(maxBlockSize);
        spec.numChannels = 1;

        dryWetMixer.prepare(spec);

        updateParameters();
    }

    // Active when ANY param is dialed in (like the EQ): every sub-slider contributes to
    // the reverb's "presence" (see updateParameters), so dragging any one engages it and
    // ramps it gradually from zero — no separate amount gate, no auto-engage jump.
    bool isActive() const override {
        return wetLevel > 1e-3f || decayTime > 1e-3f || diffusion > 1e-3f
            || dampHigh > 1e-3f || dampLow > 1e-3f || modulation > 1e-3f
            || preDelayMs > 0.5f;
    }

    void process(juce::AudioBuffer<float>& buffer) override {
        if (!enabled || bypass) return;

        const int numSamples = buffer.getNumSamples();

        juce::dsp::AudioBlock<float> block(buffer);
        dryWetMixer.pushDrySamples(block);

        auto* data = buffer.getWritePointer(0);
        for (int i = 0; i < numSamples; ++i) {
            data[i] = plate.process(data[i]);
        }

        dryWetMixer.mixWetSamples(block);
    }

    void reset() override {
        plate.reset();
        dryWetMixer.reset();
    }

    void updateParameters() override {
        // Sync public members to parameters map
        parameters["preDelay"].setDenormalized(preDelayMs);
        parameters["decayTime"].value = decayTime;
        parameters["diffusion"].value = diffusion;
        parameters["dampHigh"].value = dampHigh;
        parameters["dampLow"].value = dampLow;
        parameters["modulation"].value = modulation;
        parameters["wetLevel"].value = wetLevel;

        // Update plate parameters
        float preDelaySeconds = parameters["preDelay"].getDenormalized() / 1000.0f;
        plate.preDelaySamples = static_cast<int>(preDelaySeconds * currentSampleRate);

        // Decay: map 0-1 to 0.1-0.9 feedback. Capped well below 1.0 so the tail grows
        // gradually as you drag instead of exploding near the top (presence below carries
        // decay's visible "amount", so the feedback doesn't need to run away).
        float decayVal = parameters["decayTime"].value;
        plate.decay = 0.1f + decayVal * 0.8f;

        // Diffusion: allpass coefficient
        plate.diffusionCoeff = parameters["diffusion"].value * 0.85f + 0.1f;

        // High damping: one-pole coefficient (higher = more damping). Widened to 0.9 so
        // it cuts enough wet energy to visibly change the waveform, not just the tone.
        float dampH = parameters["dampHigh"].value;
        float dampCoeff = dampH * 0.9f;
        plate.tankL.dampHiCoeff = dampCoeff;
        plate.tankR.dampHiCoeff = dampCoeff;

        // Low damping (highpass) — widened to 0.6 for a more pronounced, visible effect.
        float dampL = parameters["dampLow"].value;
        plate.tankL.dampLoCoeff = dampL * 0.6f;
        plate.tankR.dampLoCoeff = dampL * 0.6f;

        // Modulation: LFO depth and rate — deeper/faster so the wobble is visible on the
        // waveform (depth stays within the modulated-allpass buffer headroom).
        float mod = parameters["modulation"].value;
        plate.lfoDepth = mod * 30.0f;
        plate.lfoRate = 0.3f + mod * 2.2f;

        // Presence (effective wet): EVERY param contributes, so dragging any sub-slider
        // ramps the reverb's visible/audible level gradually from zero (flavored-intensity
        // model, like the EQ bands). The per-param DSP above still shapes the character;
        // this just guarantees each slider also moves the dry/wet amount.
        float presence = 0.45f * wetLevel
                       + 0.30f * decayTime
                       + 0.22f * diffusion
                       + 0.24f * dampHigh
                       + 0.14f * dampLow
                       + 0.22f * modulation
                       + 0.20f * juce::jlimit(0.0f, 1.0f, preDelayMs / 100.0f);
        dryWetMixer.setWetMixProportion(juce::jlimit(0.0f, 1.0f, presence));
    }

    // Convenience methods
    void setPreDelay(float value) {
        parameters["preDelay"].setDenormalized(juce::jlimit(0.0f, 100.0f, value));
        updateParameters();
    }

    void setDecayTime(float value) {
        parameters["decayTime"].value = juce::jlimit(0.0f, 1.0f, value);
        updateParameters();
    }

    void setDiffusion(float value) {
        parameters["diffusion"].value = juce::jlimit(0.0f, 1.0f, value);
        updateParameters();
    }

    void setDampHigh(float value) {
        parameters["dampHigh"].value = juce::jlimit(0.0f, 1.0f, value);
        updateParameters();
    }

    void setDampLow(float value) {
        parameters["dampLow"].value = juce::jlimit(0.0f, 1.0f, value);
        updateParameters();
    }

    void setModulation(float value) {
        parameters["modulation"].value = juce::jlimit(0.0f, 1.0f, value);
        updateParameters();
    }

    void setWetLevel(float value) {
        parameters["wetLevel"].value = juce::jlimit(0.0f, 1.0f, value);
        updateParameters();
    }

    // Persistence
    void saveState(juce::XmlElement* xml) override {
        xml->setAttribute("preDelay", parameters["preDelay"].value);
        xml->setAttribute("decayTime", parameters["decayTime"].value);
        xml->setAttribute("diffusion", parameters["diffusion"].value);
        xml->setAttribute("dampHigh", parameters["dampHigh"].value);
        xml->setAttribute("dampLow", parameters["dampLow"].value);
        xml->setAttribute("modulation", parameters["modulation"].value);
        xml->setAttribute("wetLevel", parameters["wetLevel"].value);
        xml->setAttribute("bypass", bypass);
    }

    void loadState(juce::XmlElement* xml) override {
        if (xml->hasAttribute("roomSize")) {
            // Legacy format: map old Freeverb params to new Dattorro params
            float oldRoomSize = static_cast<float>(xml->getDoubleAttribute("roomSize", 0.5));
            float oldDamping = static_cast<float>(xml->getDoubleAttribute("damping", 0.5));
            parameters["decayTime"].value = oldRoomSize;
            parameters["dampHigh"].value = oldDamping;
            parameters["wetLevel"].value = static_cast<float>(xml->getDoubleAttribute("wetLevel", 0.33));
            parameters["preDelay"].value = 0.0f;
            parameters["diffusion"].value = 0.7f;
            parameters["dampLow"].value = 0.0f;
            parameters["modulation"].value = 0.3f;
        } else {
            parameters["preDelay"].value = static_cast<float>(xml->getDoubleAttribute("preDelay", 0.0));
            parameters["decayTime"].value = static_cast<float>(xml->getDoubleAttribute("decayTime", 0.5));
            parameters["diffusion"].value = static_cast<float>(xml->getDoubleAttribute("diffusion", 0.7));
            parameters["dampHigh"].value = static_cast<float>(xml->getDoubleAttribute("dampHigh", 0.5));
            parameters["dampLow"].value = static_cast<float>(xml->getDoubleAttribute("dampLow", 0.0));
            parameters["modulation"].value = static_cast<float>(xml->getDoubleAttribute("modulation", 0.3));
            parameters["wetLevel"].value = static_cast<float>(xml->getDoubleAttribute("wetLevel", 0.0));
        }
        bypass = xml->getBoolAttribute("bypass", false);

        // Sync the loaded params into the public members (the source of truth for
        // the UI sliders, effectsJson and fxKey). Without this, updateParameters()
        // below would overwrite the loaded params with the default members, so the
        // effect would come back at defaults (wet 0 = silent) on project reopen.
        preDelayMs = parameters["preDelay"].getDenormalized();
        decayTime  = parameters["decayTime"].value;
        diffusion  = parameters["diffusion"].value;
        dampHigh   = parameters["dampHigh"].value;
        dampLow    = parameters["dampLow"].value;
        modulation = parameters["modulation"].value;
        wetLevel   = parameters["wetLevel"].value;

        updateParameters();
    }

    // Public member access for editor (convenience)
    float preDelayMs = 0.0f;
    float decayTime = 0.5f;
    float diffusion = 0.7f;
    float dampHigh = 0.5f;
    float dampLow = 0.0f;
    float modulation = 0.3f;
    float wetLevel = 0.0f;
};
