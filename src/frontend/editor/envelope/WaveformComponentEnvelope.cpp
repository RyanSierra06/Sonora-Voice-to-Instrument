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

// ===== Volume envelope (crescendo/decrescendo) coordinate + hit-test helpers =====

float WaveformComponent::envelopeOffsetToX(const AudioClip& clip, int sampleOffset) const {
    float clipStartX = clip.startPosition * PIXELS_PER_SAMPLE;
    // sampleOffset is original-audio domain; the visible window starts at dataSrcOffset.
    return clipStartX + (sampleOffset - clip.dataSrcOffset) * clip.renderScale() * PIXELS_PER_SAMPLE;
}

float WaveformComponent::envelopeGainToY(float gain, float clipY, float clipHeight) const {
    float frac = juce::jlimit(0.0f, 1.0f, gain / AudioClip::ENVELOPE_MAX_GAIN);
    return clipY + clipHeight * (1.0f - frac);  // gain 0 -> bottom, MAX -> top
}

int WaveformComponent::envelopeXToOffset(const AudioClip& clip, int x) const {
    float clipStartX = clip.startPosition * PIXELS_PER_SAMPLE;
    float scale = clip.renderScale();
    if (scale < 1e-4f) scale = 1.0f;
    int visibleOff = static_cast<int>(std::lround((x - clipStartX) / PIXELS_PER_SAMPLE / scale));
    // Return an original-audio-domain offset, clamped to the visible window [W0, W1].
    int off = clip.dataSrcOffset + visibleOff;
    int W0 = clip.dataSrcOffset;
    int W1 = clip.dataSrcOffset + std::max(0, static_cast<int>(clip.data.size()) - 1);
    return juce::jlimit(W0, W1, off);
}

float WaveformComponent::envelopeYToGain(int y, float clipY, float clipHeight) const {
    if (clipHeight < 1.0f) return 1.0f;
    float frac = 1.0f - (static_cast<float>(y) - clipY) / clipHeight;
    return juce::jlimit(0.0f, AudioClip::ENVELOPE_MAX_GAIN, frac * AudioClip::ENVELOPE_MAX_GAIN);
}

int WaveformComponent::getEnvelopePointAtPosition(int x, int y, int clipIndex) const {
    if (!clips || clipIndex < 0 || clipIndex >= static_cast<int>(clips->size())) return -1;
    const auto& clip = (*clips)[clipIndex];
    if (clip.volumeEnvelope.empty()) return -1;

    float clipHeight = getHeight() - 4.0f;
    float clipY = 2.0f;
    // Generous grab radius: the dots are small and sit on a busy waveform, so a press
    // anywhere near a dot should grab it rather than fall through to "add a new point".
    const float THRESHOLD = 22.0f;

    // Only in-window points are visible/grabbable (others were trimmed off-screen).
    const int W0 = clip.dataSrcOffset;
    const int W1 = clip.dataSrcOffset + std::max(0, static_cast<int>(clip.data.size()) - 1);

    int best = -1;
    float bestDist = THRESHOLD;
    for (int i = 0; i < static_cast<int>(clip.volumeEnvelope.size()); ++i) {
        const auto& p = clip.volumeEnvelope[i];
        if (p.sampleOffset < W0 || p.sampleOffset > W1) continue;
        float px = envelopeOffsetToX(clip, p.sampleOffset);
        float py = envelopeGainToY(p.gain, clipY, clipHeight);
        float dx = static_cast<float>(x) - px;
        float dy = static_cast<float>(y) - py;
        float dist = std::sqrt(dx * dx + dy * dy);
        if (dist <= bestDist) { bestDist = dist; best = i; }
    }
    return best;
}

int WaveformComponent::getEnvelopeEdgeHandleAtPosition(int x, int y, int clipIndex) const {
    if (!clips || clipIndex < 0 || clipIndex >= static_cast<int>(clips->size())) return -1;
    const auto& clip = (*clips)[clipIndex];
    if (clip.data.empty()) return -1;

    float clipHeight = getHeight() - 4.0f;
    float clipY = 2.0f;
    const float THRESHOLD = 22.0f;  // match getEnvelopePointAtPosition's grab radius
    const int dataLen = static_cast<int>(clip.data.size());
    const int W0 = clip.dataSrcOffset;
    const int W1 = clip.dataSrcOffset + std::max(0, dataLen - 1);

    // A pinned edge dot only exists when that window edge has no REAL point on it (otherwise the
    // real dot is already drawn/grabbable). Its Y is the envelope value AT the edge.
    auto edgeHasRealPoint = [&](int off) {
        for (const auto& p : clip.volumeEnvelope) if (p.sampleOffset == off) return true;
        return false;
    };
    float clipStartX = clip.startPosition * PIXELS_PER_SAMPLE;
    float clipEndX   = clipStartX + clip.getRenderLength() * PIXELS_PER_SAMPLE;

    int best = -1;
    float bestDist = THRESHOLD;
    auto consider = [&](int edge, float px, int off) {
        if (edgeHasRealPoint(off)) return;
        float gain = clip.getEnvelopeGainAtPosition(edge == 0 ? 0 : std::max(0, dataLen - 1));
        float py = envelopeGainToY(gain, clipY, clipHeight);
        float dx = static_cast<float>(x) - px;
        float dy = static_cast<float>(y) - py;
        float dist = std::sqrt(dx * dx + dy * dy);
        if (dist <= bestDist) { bestDist = dist; best = edge; }
    };
    consider(0, clipStartX, W0);
    consider(1, clipEndX,   W1);
    return best;
}

bool WaveformComponent::isXInEnvelopeEditClip(int x) const {
    if (!clips || envelopeEditClipIndex < 0 ||
        envelopeEditClipIndex >= static_cast<int>(clips->size())) return false;
    const auto& clip = (*clips)[envelopeEditClipIndex];
    if (clip.data.empty()) return false;
    float clipStartX = clip.startPosition * PIXELS_PER_SAMPLE;
    float clipEndX = (clip.startPosition + clip.getRenderLength()) * PIXELS_PER_SAMPLE;
    return x >= clipStartX && x <= clipEndX;
}

void WaveformComponent::drawVolumeEnvelope(juce::Graphics& g, const AudioClip& clip, int clipIndex,
                                           float clipStartX, float clipWidth, float opacity) {
    float clipHeight = getHeight() - 4.0f;
    float clipY = 2.0f;
    float clipBottom = clipY + clipHeight;
    float clipEndX = clipStartX + clipWidth;
    const bool editing = (clipIndex == envelopeEditClipIndex);
    const auto& env = clip.volumeEnvelope;

    // High-contrast palette: a WHITE line/dots with a dark halo so the envelope reads
    // clearly over the accent-colored waveform, plus one uniform white highlight under
    // the line. Direction (crescendo vs decrescendo) is read from the line's slope.
    const juce::Colour kHalo  = juce::Colours::black.withAlpha(0.55f * opacity);
    const juce::Colour kLine  = juce::Colours::white.withAlpha((editing ? 1.0f : 0.8f) * opacity);

    // Dashed 100% reference baseline + label so the user always sees "normal" loudness.
    float unityY = envelopeGainToY(1.0f, clipY, clipHeight);
    if (editing) {
        g.setColour(juce::Colours::white.withAlpha(0.22f * opacity));
        const float dashes[] = { 4.0f, 4.0f };
        g.drawDashedLine(juce::Line<float>(clipStartX, unityY, clipEndX, unityY), dashes, 2, 1.0f);
        if (clipWidth > 46.0f) {
            g.setFont(juce::Font{juce::FontOptions{9.5f}});
            g.setColour(juce::Colours::white.withAlpha(0.55f * opacity));
            g.drawText("100%", juce::Rectangle<float>(clipStartX + 3.0f, unityY - 11.0f, 34.0f, 10.0f),
                       juce::Justification::centredLeft, false);
        }
    }

    if (env.empty()) return;

    auto pointXY = [&](int i) {
        return juce::Point<float>(envelopeOffsetToX(clip, env[i].sampleOffset),
                                  envelopeGainToY(env[i].gain, clipY, clipHeight));
    };

    // Polyline clipped to the visible window. Endpoints use the envelope value AT the
    // window edges (getEnvelopeGainAtPosition already does flat-hold/interp + maps through
    // dataSrcOffset), and only in-window points appear in between — so a trimmed clip shows
    // just the portion of the envelope over its visible audio.
    const int n = static_cast<int>(env.size());
    const int dataLen = std::max(1, static_cast<int>(clip.data.size()));
    const int W0 = clip.dataSrcOffset;
    const int W1 = clip.dataSrcOffset + dataLen - 1;
    std::vector<juce::Point<float>> pts;
    pts.reserve(n + 2);
    float leftY  = envelopeGainToY(clip.getEnvelopeGainAtPosition(0),           clipY, clipHeight);
    float rightY = envelopeGainToY(clip.getEnvelopeGainAtPosition(dataLen - 1), clipY, clipHeight);
    pts.push_back({ clipStartX, leftY });
    for (int i = 0; i < n; ++i)
        if (env[i].sampleOffset >= W0 && env[i].sampleOffset <= W1)
            pts.push_back(pointXY(i));
    pts.push_back({ clipEndX, rightY });

    // One uniform, subtle white highlight under the whole line. Direction (crescendo vs
    // decrescendo) is read from the line's slope, not from color.
    {
        juce::Path fillPath;
        fillPath.startNewSubPath(pts[0].x, pts[0].y);
        for (size_t i = 1; i < pts.size(); ++i) fillPath.lineTo(pts[i].x, pts[i].y);
        fillPath.lineTo(clipEndX, clipBottom);
        fillPath.lineTo(clipStartX, clipBottom);
        fillPath.closeSubPath();
        g.setColour(juce::Colours::white.withAlpha(0.12f * opacity));
        g.fillPath(fillPath);
    }

    // The envelope line: dark halo underneath, white on top.
    juce::Path line;
    line.startNewSubPath(pts[0].x, pts[0].y);
    for (size_t i = 1; i < pts.size(); ++i) line.lineTo(pts[i].x, pts[i].y);
    g.setColour(kHalo);
    g.strokePath(line, juce::PathStrokeType((editing ? 4.0f : 3.2f),
                                            juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
    g.setColour(kLine);
    g.strokePath(line, juce::PathStrokeType((editing ? 2.0f : 1.6f),
                                            juce::PathStrokeType::curved, juce::PathStrokeType::rounded));

    // The breakpoint handle DOTS (+ % labels) are NOT drawn here anymore — they're painted by
    // EnvelopeDotOverlay (a full-window pass-through layer) so the far/edge dots stick out ON TOP
    // of the clip border, adjacent clips (after a cut), and the edit dim instead of hiding behind
    // them. See drawEnvelopeHandleDots.
}

// Draw the volume-envelope handle DOTS (real breakpoints + the pinned window-edge handles) with
// their % labels, in this waveform's coordinate space. Split out of drawVolumeEnvelope so
// EnvelopeDotOverlay can render them on top of everything via a coordinate transform (the edge dots
// otherwise hide behind the clip edge/border); the waveform itself no longer draws them. Computes
// its own clip geometry (like drawFade) so the overlay can call it without pixel params. Only
// meaningful for the clip currently being envelope-edited.
void WaveformComponent::drawEnvelopeHandleDots(juce::Graphics& g, const AudioClip& clip, int clipIndex,
                                               float opacity) {
    if (clipIndex != envelopeEditClipIndex) return;
    const auto& env = clip.volumeEnvelope;
    if (env.empty()) return;

    float clipHeight = getHeight() - 4.0f;
    float clipY = 2.0f;
    float clipStartX = clip.startPosition * PIXELS_PER_SAMPLE;
    float clipEndX   = (clip.startPosition + clip.getRenderLength()) * PIXELS_PER_SAMPLE;

    const juce::Colour kHalo = juce::Colours::black.withAlpha(0.55f * opacity);

    auto pointXY = [&](int i) {
        return juce::Point<float>(envelopeOffsetToX(clip, env[i].sampleOffset),
                                  envelopeGainToY(env[i].gain, clipY, clipHeight));
    };
    const int n = static_cast<int>(env.size());
    const int dataLen = std::max(1, static_cast<int>(clip.data.size()));
    const int W0 = clip.dataSrcOffset;
    const int W1 = clip.dataSrcOffset + dataLen - 1;
    float leftY  = envelopeGainToY(clip.getEnvelopeGainAtPosition(0),           clipY, clipHeight);
    float rightY = envelopeGainToY(clip.getEnvelopeGainAtPosition(dataLen - 1), clipY, clipHeight);

    juce::Font labelFont{juce::FontOptions{10.5f}.withStyle("bold")};
    g.setFont(labelFont);
    // One dot (+ % label) draw, shared by real breakpoints and the pinned window-edge handles.
    auto drawDot = [&](juce::Point<float> p, float gain, bool active) {
        float size = active ? 16.0f : 12.0f;
        float r = size / 2.0f;
        // White dot with a dark ring; the active/hovered dot is tinted with the accent.
        g.setColour(kHalo);
        g.fillEllipse(p.x - r - 1.0f, p.y - r - 1.0f, size + 2.0f, size + 2.0f);
        g.setColour(active ? currentAccentColor.brighter(0.35f).withAlpha(opacity)
                           : juce::Colours::white.withAlpha(opacity));
        g.fillEllipse(p.x - r, p.y - r, size, size);
        g.setColour((active ? juce::Colours::white : juce::Colours::black).withAlpha(0.8f * opacity));
        g.drawEllipse(p.x - r, p.y - r, size, size, active ? 2.0f : 1.5f);

        // Percentage label on a dark pill, placed above the dot (below if near the top).
        juce::String pct = juce::String(juce::roundToInt(gain * 100.0f)) + "%";
        float tw = juce::GlyphArrangement::getStringWidth(labelFont, pct) + 8.0f;
        float th = 13.0f;
        float lx = juce::jlimit(clipStartX + 1.0f, clipEndX - tw - 1.0f, p.x - tw * 0.5f);
        float ly = p.y - r - th - 3.0f;
        if (ly < clipY + 1.0f) ly = p.y + r + 3.0f; // flip below if no room above
        g.setColour(juce::Colours::black.withAlpha(0.6f * opacity));
        g.fillRoundedRectangle(lx, ly, tw, th, 3.0f);
        g.setColour(juce::Colours::white.withAlpha(opacity));
        g.drawText(pct, juce::Rectangle<float>(lx, ly, tw, th), juce::Justification::centred, false);
    };

    bool hasLeftEdge = false, hasRightEdge = false;
    for (int i = 0; i < n; ++i) {
        if (env[i].sampleOffset < W0 || env[i].sampleOffset > W1) continue;  // off-window (trimmed)
        if (env[i].sampleOffset == W0) hasLeftEdge = true;
        if (env[i].sampleOffset == W1) hasRightEdge = true;
        bool active = (i == envelopeDragPointIndex) || (i == envelopeHoveredPointIndex)
                   || (i == envelopeSelectedPointIndex);
        drawDot(pointXY(i), env[i].gain, active);
    }

    // Pinned window-edge dots: after a CUT/trim the section's real end points sit off-window, so
    // it would otherwise show a bare line with no handles. Draw a grabbable dot at each edge that
    // lacks a real point, at the envelope value there — the first drag bakes them into real points.
    if (!hasLeftEdge)
        drawDot({ clipStartX, leftY },  clip.getEnvelopeGainAtPosition(0),
                envelopeDragPointIndex == kEnvEdgeLeft);
    if (!hasRightEdge && W1 > W0)
        drawDot({ clipEndX, rightY },   clip.getEnvelopeGainAtPosition(dataLen - 1),
                envelopeDragPointIndex == kEnvEdgeRight);
}
