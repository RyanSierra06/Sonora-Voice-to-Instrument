#pragma once

#include <juce_core/juce_core.h>
#include <juce_audio_basics/juce_audio_basics.h>
#include "fx/EffectSystem.h"   // StereoBuffer, AudioEffect
#include <vector>
#include <memory>
#include <string>

// Shared in-app C++ effect-chain renderer used by BOTH the live preview
// (LiveFxPreviewProcessor, decimated + persistent chain) and the committed/baked
// render (EffectRenderProcessor, full quality). Centralising the effect factory,
// JSON param mapping, and the process core guarantees the applied effect is the
// SAME one shown while dragging — one engine, no preview-vs-commit mismatch.
namespace cppfx {

constexpr int kBlockSize = 1024;  // prepare/process block (bounds oversampling)

// Render-cost cap for the AUDIO that is played and baked (fxLeft/fxRight + sidecars).
// High enough that all normal-length clips render at full resolution (F=1); decimation
// is only a safety net for genuinely extreme (very long + heavy) clips. kMaxDecim
// bounds the tail. (Full-res ≈ up to ~22 s distortion / ~11 s reverb / ~7.5 s pitch.)
constexpr int kWeightedBudget = 2000000;   // committed/baked AUDIO budget (full quality)

// Render-cost cap for the DISPLAYED waveform (the live preview AND the committed
// fxDisplay both use this — so the on-screen shape stays byte-identical from drag →
// release → reopen → reload, with no shift). Lighter than kWeightedBudget so heavy
// STACKS update instantly while the played audio stays full quality. Reverb is weight
// 1 now, so a lone reverb still renders at F=1 (full waveform detail) here; only stacks
// of fractional-delay effects (chorus/phaser/…) decimate. This is THE preview
// speed/quality knob: lower = faster but softer stacked waveforms, higher = sharper but
// heavier.
constexpr int kPreviewBudget  = 600000;    // displayed-waveform budget (preview + fxDisplay)
constexpr int kMaxDecim       = 16;

// Relative per-sample DSP cost of each effect (cheapest = 1). The render budget is
// divided by the chain's total weight so stacking effects decimates more instead of
// slowing down. Reverb (Dattorro) and pitch (Signalsmith) are heaviest. Used for the
// AUDIO render (renderChain @ kWeightedBudget) — full quality.
int effectCostWeight(const juce::String& type);

// Weight used ONLY for the DISPLAYED-waveform decimation (the live preview +
// renderDisplayMono @ kPreviewBudget). Identical to effectCostWeight EXCEPT reverb and
// pitch are weighted heavier so their preview decimates more and tracks the slider as
// fast as the light effects — without touching the full-quality audio (which still uses
// effectCostWeight). These two numbers are the reverb/pitch preview speed↔sharpness knob.
int effectDisplayCostWeight(const juce::String& type);

// Integer decimation factor for a clip of n samples whose chain has the given total
// cost weight, against `budget` (samples). 1 = full resolution (the common case).
// The preview and the commit both pass kWeightedBudget, so they pick the same factor
// and produce the identical render.
int decimationFactor(int n, int totalWeight, int budget = kWeightedBudget);

// Box-average `dry` by factor F (crude anti-alias). F<=1 returns a plain copy.
std::vector<float> decimate(const std::vector<float>& dry, int F);

// Create a fresh C++ effect for a serialized "type" (mirrors AudioClip::effectsJson),
// or nullptr if the type has no in-app C++ DSP (legacy lofi/tape/etc.).
std::shared_ptr<AudioEffect> createFxEffect(const juce::String& type);

// Apply serialized params onto an effect (INVERSE of effectsJson). Frequency-like
// params are clamped below Nyquist for the given (possibly decimated) sampleRate so
// low-SR coefficient math can't NaN/assert.
void configureFxEffect(AudioEffect& e, const juce::var& obj, double sampleRate);

// Render a prepared+configured chain over `decimated` (length m) and return a
// mono-duplicated STEREO buffer of `outLength`, trimming pitch-shifter latency and
// linearly upsampling by factor F. `scratch` is reused to avoid per-call allocation.
StereoBuffer processChain(std::vector<std::shared_ptr<AudioEffect>>& chain,
                          const std::vector<float>& decimated, int F, int outLength,
                          juce::AudioBuffer<float>& scratch);

// Build a FRESH chain from effectsJson and render `dry`, decimating only as much as
// `budget` requires (default = the full-quality AUDIO budget). When `useDisplayWeights`
// is true the decimation uses effectDisplayCostWeight (heavier reverb/pitch) — for the
// displayed waveform only. Returns empty when there are no C++-renderable effects.
StereoBuffer renderChain(const std::vector<float>& dry, const std::string& effectsJson,
                         int sampleRate, int budget = kWeightedBudget,
                         bool useDisplayWeights = false);

// Render the DISPLAYED (waveform) mono mix at kPreviewBudget — the SAME path the live
// preview uses — so the committed fxDisplay is byte-identical to the last preview frame
// (no shift on commit/reload). Returns empty when there are no C++-renderable effects.
std::vector<float> renderDisplayMono(const std::vector<float>& dry,
                                     const std::string& effectsJson, int sampleRate);

}  // namespace cppfx
