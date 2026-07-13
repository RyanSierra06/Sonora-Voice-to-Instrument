#include "editor/core/MainComponent.h"
#include "app/ViewManager.h"
#include "project/ProjectManager.h"
#include "common/ColorPalette.h"
#include "common/TitleLogo.h"
#include "editor/effects/FLStudioEffectsDialog.h"
#include "fx/effects/ReverbEffect.h"
#include "fx/effects/DelayEffect.h"
#include "fx/effects/PitchShiftEffect.h"
#include "fx/effects/CompressorEffect.h"
#include "fx/effects/EqualizerEffect.h"
#include "fx/effects/ChorusEffect.h"
#include "fx/effects/DistortionEffect.h"
#include "fx/effects/FilterEffect.h"
#include "fx/effects/LimiterEffect.h"
#include "fx/effects/NoiseGateEffect.h"
#include "fx/CppFxChain.h"
#include <signalsmith-stretch.h>
#include <juce_gui_basics/juce_gui_basics.h>
#include <portaudio.h>
#include <algorithm>
#include <cmath>
#include <iomanip>
#include <sstream>
#include <functional>
#include "editor/internal/EditorColors.h"
#include "editor/internal/AudioMath.h"
#include "editor/internal/FadeGeometry.h"
#include "editor/internal/FxNames.h"
#include "editor/internal/DAWLookAndFeel.h"


// (Re)build the cheap playback buffer when stale. This is FAST (linear resample, no FFT),
// so it never blocks the message/audio thread. The high-quality pitch-preserving stretch
// is computed off-thread and swapped into speedData by MainComponent::applyStretchResult.
// Cache key is (data.size(), playbackSpeed); cheap when already fresh (cheap or HQ).
void AudioClip::ensureSpeedBuffer() const {
    if (isSpeedNormal() || data.empty()) {
        speedData.clear();
        speedData.shrink_to_fit();
        speedCacheBaseLen = static_cast<int>(data.size());
        speedCacheSpeed = playbackSpeed;
        speedIsHQ = false;
        speedCacheDataFP = dataFingerprint();
        return;
    }
    const int baseLen = static_cast<int>(data.size());
    const uint64_t fp = dataFingerprint();
    if (speedCacheBaseLen == baseLen
        && std::abs(speedCacheSpeed - playbackSpeed) < 1e-6f
        && speedCacheDataFP == fp
        && !speedData.empty()) {
        return;  // cache fresh (cheap or HQ) for this exact data content
    }
    // Same length as the HQ stretch (round(baseLen/speed)) so the later HQ swap is seamless.
    speedData = linearResampleToLength(data, getRenderLength());
    speedCacheBaseLen = baseLen;
    speedCacheSpeed = playbackSpeed;
    speedCacheDataFP = fp;
    speedIsHQ = false;
}

void AudioClip::resourceDataKeepingTrim(const std::vector<float>& full) {
    if (full.empty()) return;
    const int visibleLen = static_cast<int>(data.size());
    const bool trimmed = !originalData.empty()
        && (dataSrcOffset > 0 || visibleLen != static_cast<int>(originalData.size()));
    if (!trimmed) { data = full; return; }
    const int fullSize = static_cast<int>(full.size());
    const int start = juce::jlimit(0, fullSize, dataSrcOffset);
    const int end   = juce::jlimit(start, fullSize, start + visibleLen);
    data.assign(full.begin() + start, full.begin() + end);
}

float AudioClip::curveFromMidGain(float m, bool fadeOut) {
    m = juce::jlimit(0.02f, 0.985f, m);
    const float a = fadeOut ? std::acos(m) : std::asin(m);
    const float frac = (2.0f / juce::MathConstants<float>::pi) * a;             // = 0.5^p, in (0,1)
    const float p = std::log(juce::jlimit(1.0e-4f, 0.9999f, frac)) / std::log(0.5f);
    return juce::jlimit(0.7f, 1.8f, p);   // gentle range -> clear variation, never a sharp/pointed curve
}

float AudioClip::midGainFromCurve(float curve, bool fadeOut) {
    const float a = std::pow(0.5f, curve) * juce::MathConstants<float>::halfPi;
    return fadeOut ? std::cos(a) : std::sin(a);
}

void AudioClip::clampFadeInMid() {
    const int span = fadeInEndBase - fadeInStartBase;
    if (span < 2) { fadeInMidBase = fadeInStartBase; fadeInMidGain = 0.0f; return; }
    fadeInMidBase = (fadeInStartBase + fadeInEndBase) / 2;        // locked to the midpoint (vertical-only)
    const float midU = static_cast<float>(fadeInMidBase - fadeInStartBase) / static_cast<float>(span);
    const float T = fadeInTopGain;
    fadeInMidGain = juce::jlimit(T * midU * midU, T * midU * (2.0f - midU), fadeInMidGain);
}

void AudioClip::clampFadeOutMid() {
    const int span = fadeOutEndBase - fadeOutStartBase;
    if (span < 2) { fadeOutMidBase = fadeOutStartBase; fadeOutMidGain = 0.0f; return; }
    fadeOutMidBase = (fadeOutStartBase + fadeOutEndBase) / 2;
    const float midU = static_cast<float>(fadeOutMidBase - fadeOutStartBase) / static_cast<float>(span);
    const float T = fadeOutTopGain;
    fadeOutMidGain = juce::jlimit(T * (1.0f - midU) * (1.0f - midU), T * (1.0f - midU * midU), fadeOutMidGain);
}

void AudioClip::migrateFadeCurveToMid() {
    if (hasFadeIn())  { fadeInMidBase  = (fadeInStartBase  + fadeInEndBase)  / 2; fadeInMidGain  = fadeInTopGain  * midGainFromCurve(fadeInCurve,  false); clampFadeInMid(); }
    if (hasFadeOut()) { fadeOutMidBase = (fadeOutStartBase + fadeOutEndBase) / 2; fadeOutMidGain = fadeOutTopGain * midGainFromCurve(fadeOutCurve, true);  clampFadeOutMid(); }
}

void AudioClip::collapseTinyFades() {
    const double pxPerSample = static_cast<double>(renderScale()) * (120.0 / 44100.0);
    const int minSpan = (pxPerSample > 1e-9) ? std::max(2, static_cast<int>(std::ceil(8.0 / pxPerSample))) : 2;  // ~8px = dot radius (kFadeHandleR)
    const int len = static_cast<int>(data.size());
    if (fadeInEndBase  - fadeInStartBase  < minSpan) { fadeInStartBase  = fadeInEndBase  = dataSrcOffset;       fadeInTopGain  = 1.0f; fadeInMidBase  = dataSrcOffset;       fadeInMidGain  = 0.0f; }
    if (fadeOutEndBase - fadeOutStartBase < minSpan) { fadeOutStartBase = fadeOutEndBase = dataSrcOffset + len; fadeOutTopGain = 1.0f; fadeOutMidBase = dataSrcOffset + len; fadeOutMidGain = 0.0f; }
}

void AudioClip::clampFades() {
    collapseTinyFades();   // sub-pixel slivers are rests, never detached dots
    if (fadeInEndBase  < fadeInStartBase)  fadeInEndBase  = fadeInStartBase;
    if (fadeOutEndBase < fadeOutStartBase) fadeOutStartBase = fadeOutEndBase;
    const int gap = fadeDotGapSamples();
    if (hasFadeIn() && hasFadeOut() && fadeOutStartBase < fadeInEndBase + gap)
        fadeOutStartBase = std::min(fadeOutEndBase, fadeInEndBase + gap);
    // A collapsed fade carries no top gain: reset it so a stale partial value can't scale the clip.
    if (!hasFadeIn())  { fadeInStartBase = fadeInEndBase; fadeInTopGain = 1.0f; }
    if (!hasFadeOut()) { fadeOutStartBase = fadeOutEndBase; fadeOutTopGain = 1.0f; }
    // Keep the mid control points valid within the (possibly changed) spans.
    if (hasFadeIn())  clampFadeInMid();  else { fadeInMidBase = fadeInStartBase;  fadeInMidGain = 0.0f; }
    if (hasFadeOut()) clampFadeOutMid(); else { fadeOutMidBase = fadeOutStartBase; fadeOutMidGain = 0.0f; }
}

void AudioClip::migrateLegacyRigidFade() {
    if (fadeInRigid)  { fadeInSamples  = std::max(0, fadeInSamples  - fadeInOffset);  fadeInRigid  = false; fadeInOffset  = 0; }
    if (fadeOutRigid) { fadeOutSamples = std::max(0, fadeOutSamples - fadeOutOffset); fadeOutRigid = false; fadeOutOffset = 0; }
}

void AudioClip::rebuildFadeAnchorsFromLegacy() {
    const int len = static_cast<int>(data.size());
    if (fadeInSamples > 0 && len > 0) {
        fadeInStartBase = dataSrcOffset;
        fadeInEndBase   = dataSrcOffset + std::min(fadeInSamples, len);
    } else { fadeInStartBase = fadeInEndBase = dataSrcOffset; }
    if (fadeOutSamples > 0 && len > 0) {
        fadeOutEndBase   = dataSrcOffset + len;
        fadeOutStartBase = dataSrcOffset + len - std::min(fadeOutSamples, len);
    } else { fadeOutStartBase = fadeOutEndBase = dataSrcOffset + len; }
    fadeAnchorsLoaded = true;
    clampFades();
    migrateFadeCurveToMid();   // old projects store the curve exponent, not a mid point
}
