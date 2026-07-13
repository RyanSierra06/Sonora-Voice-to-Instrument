#pragma once

#include <juce_core/juce_core.h>
#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_dsp/juce_dsp.h>
#include <juce_graphics/juce_graphics.h>
#include <string>
#include <map>
#include <memory>
#include <array>
#include <vector>

// A simple 2-channel (L/R) audio buffer used across the playback + export bus.
// The app's audio is now stereo so effects (reverb/delay/chorus) have width.
// `empty()`/`size()` (size = frame count; L and R stay equal length) shim the
// std::vector<float> interface so call sites that fed a mono buffer compile
// unchanged via `auto`.
struct StereoBuffer {
    std::vector<float> left, right;
    bool empty() const { return left.empty(); }
    size_t size() const { return left.size(); }
    void resize(size_t n, float v = 0.0f) { left.assign(n, v); right.assign(n, v); }
};

// Effect types available in the system
enum class EffectType {
    None,
    Reverb,
    Delay,
    PitchShift,
    Compressor,
    Equalizer,
    Chorus,
    Distortion,
    Filter,
    Limiter,
    NoiseGate,
    Phaser,
    LoFi,
    Tape,
    Telephone,
    Flanger,
    Tremolo,
    AutoPan
};

// Parameter for an audio effect with normalized value (0.0-1.0)
struct EffectParameter {
    std::string name;
    float value;           // Normalized 0.0-1.0
    float minValue;
    float maxValue;
    float defaultValue;
    std::string unit;      // "Hz", "%", "ms", "dB", "semitones", etc.

    EffectParameter() : name(""), value(0.5f), minValue(0.0f), maxValue(1.0f), defaultValue(0.5f), unit("") {}

    EffectParameter(std::string n, float val, float minVal, float maxVal, float defVal, std::string u)
        : name(n), value(val), minValue(minVal), maxValue(maxVal), defaultValue(defVal), unit(u) {}

    // Convert normalized value to actual parameter value
    float getDenormalized() const {
        return minValue + value * (maxValue - minValue);
    }

    // Set from denormalized value
    void setDenormalized(float denormalizedValue) {
        value = (denormalizedValue - minValue) / (maxValue - minValue);
        value = juce::jlimit(0.0f, 1.0f, value);
    }
};

// Base class for all audio effects
class AudioEffect {
public:
    EffectType type = EffectType::None;
    std::string name;
    bool enabled = false;
    bool bypass = false;
    std::map<std::string, EffectParameter> parameters;

    virtual ~AudioEffect() = default;

    // Prepare effect for processing (called when sample rate changes)
    virtual void prepare(double sampleRate, int maxBlockSize) = 0;

    // Process audio buffer
    virtual void process(juce::AudioBuffer<float>& buffer) = 0;

    // Reset effect state
    virtual void reset() = 0;

    // Update parameters (called from audio thread)
    virtual void updateParameters() = 0;

    // Check if effect has parameters
    bool hasParameters() const { return !parameters.empty(); }

    // Get parameter by name
    EffectParameter* getParameter(const std::string& paramName) {
        auto it = parameters.find(paramName);
        if (it != parameters.end()) {
            return &(it->second);
        }
        return nullptr;
    }

    // Persistence methods
    virtual void saveState(juce::XmlElement* xml) = 0;
    virtual void loadState(juce::XmlElement* xml) = 0;

    // Getters
    virtual std::string getName() const { return name; }
    bool isBypassed() const { return bypass; }
    void setBypassed(bool shouldBypass) { bypass = shouldBypass; }

    // True when the effect's current parameters would audibly change the signal
    // (i.e. the user has "dialed it in"). Drives the `enabled` flag and decides
    // whether the effect is baked into a clip's audio. Default false; each
    // concrete effect overrides with its own neutral/off test.
    virtual bool isActive() const { return false; }

    // Bring the effect to an audible state when the user touches a "character"
    // sub-slider while the effect is still at its neutral/off amount — so every
    // dropdown slider does something immediately (like the EQ bands). Only ever sets
    // the amount/mix/wet gate to a sensible default WHEN it is ~0, so it never
    // overrides a user-chosen amount. Default no-op (EQ/pitch engage via their own
    // sliders). Callers run updateParameters() afterwards.
    virtual void ensureEngaged() {}

    // Processing latency in samples (at the prepared sample rate). Most effects are
    // zero-latency; the pitch shifter delays its output. The live preview uses this
    // to flush + align (render extra samples, then trim the leading latency).
    virtual int latencySamples() const { return 0; }
};

// Mixer track with effect chain (FL Studio style)
struct MixerTrack {
    std::string name;
    float volume = 1.0f;
    bool muted = false;
    bool solo = false;
    juce::Colour color;

    // Up to 8 effect slots (FL Studio standard)
    std::array<std::shared_ptr<AudioEffect>, 8> effectSlots;

    // JUCE DSP processing spec
    juce::dsp::ProcessSpec spec;
    bool effectsPrepared = false;

    MixerTrack() : name("Mixer Track"), color(0xff4a9eff) {}

    // Prepare all effects for processing
    void prepareEffects(double sampleRate, int maxBlockSize, int numChannels = 1) {
        spec.sampleRate = sampleRate;
        spec.maximumBlockSize = static_cast<juce::uint32>(maxBlockSize);
        spec.numChannels = static_cast<juce::uint32>(numChannels);

        for (auto& effect : effectSlots) {
            if (effect != nullptr) {
                effect->prepare(sampleRate, maxBlockSize);
            }
        }
        effectsPrepared = true;
    }

    // Process audio through all enabled effects in the chain
    void processEffects(juce::AudioBuffer<float>& buffer) {
        if (!effectsPrepared || muted) return;

        for (auto& effect : effectSlots) {
            if (effect != nullptr && effect->enabled && !effect->bypass) {
                effect->process(buffer);
            }
        }
    }

    // Get first empty effect slot index, or -1 if all slots full
    int getFirstEmptySlot() const {
        for (int i = 0; i < static_cast<int>(effectSlots.size()); ++i) {
            if (effectSlots[i] == nullptr) {
                return i;
            }
        }
        return -1;
    }

    // Check if track has any effects
    bool hasEffects() const {
        for (const auto& effect : effectSlots) {
            if (effect != nullptr) {
                return true;
            }
        }
        return false;
    }

    // Count number of active effects
    int getEffectCount() const {
        int count = 0;
        for (const auto& effect : effectSlots) {
            if (effect != nullptr) {
                count++;
            }
        }
        return count;
    }
};
