#pragma once

#include <cmath>

// Master-sum soft clipper shared by the realtime playback callback and the WAV export,
// so an exported mix saturates exactly like the monitored one. Unity gain below the
// knee, then a tanh knee that approaches ±1.0 asymptotically. The curve is
// C1-continuous at ±kSoftClipKnee, so a summed mix crossing the knee never produces a
// sample-to-sample jump. The knee matches the 0.9 peak ceiling converted clips are
// rendered with, so any single unboosted clip passes through bit-exact.
constexpr float kSoftClipKnee = 0.9f;

inline float softClipSample(float x) {
    const float a = std::abs(x);
    if (a <= kSoftClipKnee) return x;
    const float shaped = kSoftClipKnee
        + (1.0f - kSoftClipKnee) * std::tanh((a - kSoftClipKnee) / (1.0f - kSoftClipKnee));
    return x < 0.0f ? -shaped : shaped;
}
