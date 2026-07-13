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

// ===== Fade in / out editor coordinate + hit-test helpers =====

// Screen X of a fade handle (the INNER end of a fade, where the gain reaches its top). effFadeIn/
// effFadeOut give the inner end as a visible-`data` offset (derived from the base anchors + the
// current window), converted to the original-audio domain envelopeOffsetToX expects by adding
// dataSrcOffset — so it tracks trim/extend + tempo like the envelope dots.

float WaveformComponent::fadeHandleX(const AudioClip& clip, int handle) const {
    const int len = static_cast<int>(clip.data.size());
    int visOff = (handle == 0) ? clip.effFadeIn() : (len - clip.effFadeOut());
    visOff = juce::jlimit(0, std::max(0, len), visOff);
    return envelopeOffsetToX(clip, clip.dataSrcOffset + visOff);
}

// Gain (0..1) -> screen Y in the fade band [top edge .. clip bottom]. gain 1.0 sits on the top
// edge (kFadeHandleTopPx), gain 0 at the bottom. Used by both the ramp draw and the dot so they
// agree — a rigid (cut) fade whose ramp ends mid-height keeps its dot on that end, not floating up.
float WaveformComponent::fadeGainToY(float gain) const {
    const float clipY = 2.0f;
    const float clipBottom = clipY + (getHeight() - 4.0f);
    const float topY = clipY + kFadeHandleTopPx;
    return topY + (clipBottom - topY) * (1.0f - juce::jlimit(0.0f, 1.0f, gain));
}

float WaveformComponent::fadeYToGain(float y) const {
    const float clipY = 2.0f;
    const float clipBottom = clipY + (getHeight() - 4.0f);
    const float topY = clipY + kFadeHandleTopPx;
    if (clipBottom <= topY) return 1.0f;
    return juce::jlimit(0.0f, 1.0f, 1.0f - (y - topY) / (clipBottom - topY));
}

// On-screen centre of a fade handle dot: the inner end of the fade (fadeHandleX) — at the top
// corner when there's no fade yet, pulled inward as the fade grows — dropped kFadeHandleTopPx
// below the top so it isn't clipped, and inset kFadeEdgePad so it clears the clip border. The
// two dots are kept at least minSep apart (pinned to opposite ends on a tiny clip) so a small /
// fully-overlapping fade never stacks them into an ungrabbable deadlock. Shared by drawFade +
// getFadeHandleAtPosition so display + grab always agree.
juce::Point<float> WaveformComponent::fadeHandlePos(const AudioClip& clip, int handle) const {
    const float clipStartX = clip.startPosition * PIXELS_PER_SAMPLE;
    const float clipEndX   = (clip.startPosition + clip.getRenderLength()) * PIXELS_PER_SAMPLE;
    const int   len = static_cast<int>(clip.data.size());
    float lo = clipStartX + kFadeEdgePad;
    float hi = clipEndX   - kFadeEdgePad;
    if (hi < lo) { lo = hi = 0.5f * (clipStartX + clipEndX); }  // pathologically tiny clip

    const float rClamp = kFadeHandleR + 2.0f;
    auto clampOnScreen = [&](juce::Point<float> p) {
        // X: keep only the dot's CENTRE on the component (so it stays grabbable) but DON'T inset it
        // into the clip — a fade dot sits exactly on the clip edge, sticking out toward the track
        // controls rather than being pushed inward. The rest line / ramp follow the dot x, so a fade
        // always begins exactly on the edge. Y: clamp the bottom to the clip's BOTTOM line (gain 0,
        // = fadeGainToY(0)), NOT a dot-radius above it — so a dot dragged to the bottom rides all the
        // way down ONTO the line (intersecting the clip's lower edge) instead of detaching above it.
        const float clipBottom = static_cast<float>(getHeight()) - 2.0f;   // == fadeGainToY(0)
        p.x = juce::jlimit(0.0f, std::max(0.0f, static_cast<float>(getWidth())), p.x);
        p.y = juce::jlimit(rClamp, std::max(rClamp, clipBottom), p.y);
        return p;
    };

    // Mid handles (2 = fade-in mid, 3 = fade-out mid): the 2D control point the curve passes through,
    // drawn at its stored (midBase, midGain). Dragging it (in X and Y) reshapes the curve.
    if (handle >= 2) {
        if (handle == 2) {
            if (!clip.hasFadeIn()) return clampOnScreen({ lo, fadeGainToY(1.0f) });
            return clampOnScreen({ envelopeOffsetToX(clip, clip.fadeInMidBase),
                                   fadeGainToY(clip.fadeInMidGain) });
        } else {
            if (!clip.hasFadeOut()) return clampOnScreen({ hi, fadeGainToY(1.0f) });
            return clampOnScreen({ envelopeOffsetToX(clip, clip.fadeOutMidBase),
                                   fadeGainToY(clip.fadeOutMidGain) });
        }
    }

    // Y of a length dot: the gain the fade actually REACHES at its visible inner end, so the dot always
    // sits exactly on the ramp's end. When the fade completes in-window this is fadeIn/OutTopGain (the
    // user-draggable completion gain); when a cut clips the fade before it completes (base-domain anchors
    // extend past the window) it's the PARTIAL gain at the window edge — no detached dot / vertical jump.
    const int dlen = static_cast<int>(clip.data.size());
    auto dotY = [&](int h) {
        // The completion dot sits at the gain the ramp REACHES at its inner end: the fade's top gain when
        // it completes in-window, else the PARTIAL gain at the window edge (a cut clipped it). NB the gain
        // function returns FULL past the completion (the fade only affects its own extent), so read the
        // top gain directly rather than sampling at/after the completion sample.
        if (h == 0) {
            const bool inWindow = clip.fadeInEndBase <= clip.dataSrcOffset + dlen;
            return fadeGainToY(inWindow ? clip.fadeInTopGain : clip.fadeInGainAt(std::max(0, dlen - 1)));
        }
        const bool inWindow = clip.fadeOutStartBase >= clip.dataSrcOffset;
        return fadeGainToY(inWindow ? clip.fadeOutTopGain : clip.fadeOutGainAt(0));
    };

    // Natural completion x (offToX of the inner end) — clamped on-screen only, NOT inward by
    // kFadeEdgePad, so the dot sits exactly where its ramp ends (no chord/kink, no overshoot).
    float inX  = fadeHandleX(clip, 0);
    float outX = fadeHandleX(clip, 1);
    float inY  = dotY(0);
    float outY = dotY(1);

    // No collision nudge needed: clampFades keeps a min gap between the fade-in and fade-out, so the
    // two length dots are always >= minSep apart at their natural completions (each on its own line).

    // Safety net: keep the whole dot (active radius) on-screen so it never clips at a lane edge.
    return clampOnScreen({ (handle == 0) ? inX : outX, (handle == 0) ? inY : outY });
}

bool WaveformComponent::fadeHandleVisible(const AudioClip& clip, int handle) const {
    const int len = static_cast<int>(clip.data.size());
    if (handle >= 2) {
        const int fade = (handle == 2) ? clip.effFadeIn() : clip.effFadeOut();
        if (fade <= 0) return false;                                  // no fade -> no mid dot
        return fade * clip.renderScale() * PIXELS_PER_SAMPLE >= kFadeMidMinWidth;
    }
    // Length / rest dot: shown so you can see/grab the opposite fade (e.g. the fade-out after
    // cutting on a fade-in). EXCEPT: hide a ZERO-length rest dot when the opposite fade fills the
    // clip — there is no room for this fade, and its rest dot would otherwise sit on the edge right
    // where the opposite (spanning) fade's completion dot lands. A non-zero fade's own dot is always
    // shown.
    const int gap = clip.fadeDotGapSamples();
    const int ownFade = (handle == 0) ? clip.effFadeIn()  : clip.effFadeOut();
    const int otherLen = (handle == 0) ? clip.effFadeOut() : clip.effFadeIn();
    if (ownFade <= 0 && otherLen >= len - gap) return false;   // opposite fills the clip -> no room
    return true;
}

// Grab the nearest dot within a generous radius of its drawn position. Returns 0..3 (0/1 = fade
// in/out length, 2/3 = fade in/out MID curve dot) or -1, honoring fadeHandleVisible.
int WaveformComponent::getFadeHandleAtPosition(int x, int y, int clipIndex) const {
    if (!clips || clipIndex < 0 || clipIndex >= static_cast<int>(clips->size())) return -1;
    const auto& clip = (*clips)[clipIndex];
    if (clip.data.empty()) return -1;
    int best = -1; float bestDist = kFadeGrabRadius;
    for (int h = 0; h < 4; ++h) {
        if (!fadeHandleVisible(clip, h)) continue;
        auto p = fadeHandlePos(clip, h);
        float d = std::hypot(static_cast<float>(x) - p.x, static_cast<float>(y) - p.y);
        if (d <= bestDist) { bestDist = d; best = h; }
    }
    return best;
}

bool WaveformComponent::isXInFadeEditClip(int x) const {
    if (!clips || fadeEditClipIndex < 0 ||
        fadeEditClipIndex >= static_cast<int>(clips->size())) return false;
    const auto& clip = (*clips)[fadeEditClipIndex];
    if (clip.data.empty()) return false;
    float clipStartX = clip.startPosition * PIXELS_PER_SAMPLE;
    float clipEndX = (clip.startPosition + clip.getRenderLength()) * PIXELS_PER_SAMPLE;
    return x >= clipStartX && x <= clipEndX;
}

// Draw the inline fade in/out editor over a clip: a ramp on each SIDE edge (fade-in rises from
// the left edge, fade-out from the right) with a draggable dot at the inner end you pull in from
// the top corner — and NO line across the clip body. When a fade is 0 its ramp is just a short
// vertical "rest" line with the dot parked on top. Drawn as a BOLD white line so it's easy to see +
// grab, then the handle DOTS on top. Rendered by FadeDotOverlay (a full-window pass-through layer)
// so the line + dots stick out OVER the track-controls column instead of being clipped by the lane
// viewport. Only the clip being fade-edited draws this; otherwise the taper is baked in the waveform.
void WaveformComponent::drawFade(juce::Graphics& g, const AudioClip& clip, int clipIndex, float opacity) {
    if (clipIndex != fadeEditClipIndex || clip.data.empty()) return;
    const float clipStartX = clip.startPosition * PIXELS_PER_SAMPLE;
    const float clipWidth  = clip.getRenderLength() * PIXELS_PER_SAMPLE;
    const float clipHeight = getHeight() - 4.0f;
    const float clipY = 2.0f;
    const float clipBottom = clipY + clipHeight;
    const float clipEndX = clipStartX + clipWidth;
    const int len = static_cast<int>(clip.data.size());
    if (len <= 0) return;

    auto offToX = [&](int visOff) {
        return envelopeOffsetToX(clip, clip.dataSrcOffset + juce::jlimit(0, len, visOff));
    };
    auto gainToY = [&](float gain) { return fadeGainToY(gain); };  // shared with fadeHandlePos

    // BOLD white line with a dark halo so it clearly sticks out on top of the clip.
    const juce::Colour kHalo = juce::Colours::black.withAlpha(0.6f * opacity);
    const juce::Colour kLine = juce::Colours::white.withAlpha(opacity);
    const float haloW = 5.0f;
    const float lineW = 3.5f;

    // One edge ramp: equal-power curve from the bottom side-corner up to the apex (the dot); a
    // zero fade degenerates to a bold vertical rest line at restX (the inset dot x). dir = +1
    // steps inward from the LEFT edge (fade-in), -1 from the RIGHT edge (fade-out).
    auto drawRamp = [&](int fadeLen, juce::Point<float> endDot, int dir) {
        // The fade's OUTER end is anchored to the true clip edge (left for fade-in, right for
        // fade-out) at the fade's EDGE gain (0 for an ordinary fade; partial for the continuation
        // half of a cut-through fade) — so the line always starts exactly on the edge with no kink;
        // only the apex end is the (clamped) dot.
        const float edgeX    = (dir > 0) ? clipStartX : clipEndX;
        const float edgeGain = (dir > 0) ? clip.fadeInEdgeGainNow() : clip.fadeOutEdgeGainNow();
        std::vector<juce::Point<float>> pts;
        if (fadeLen > 0) {
            const float fadeW = std::abs(endDot.x - edgeX);
            const int N = juce::jlimit(48, 160, static_cast<int>(std::lround(fadeW)));
            for (int i = 0; i <= N; ++i) {
                int step = static_cast<int>(std::lround((double)i / N * fadeLen));
                int off = (dir > 0) ? juce::jlimit(0, len - 1, step)
                                    : juce::jlimit(0, len - 1, len - 1 - step);
                // Each edge plots its OWN fade component so the two curves are independent.
                float gain = (dir > 0) ? clip.fadeInGainAt(off) : clip.fadeOutGainAt(off);
                pts.push_back({ offToX(off), gainToY(gain) });
            }
            pts.front() = { edgeX, gainToY(edgeGain) };  // START exactly on the clip edge at its real gain
            pts.back()  = endDot;                        // END exactly at the length dot (no stub past it)
        } else {
            pts.push_back({ endDot.x, clipBottom });  // rest line rises straight up to the dot (aligned even if the dot is clamped on-screen)
            pts.push_back(endDot);
        }
        // Build a SMOOTH path through the samples (quadratic-Bezier through midpoints -> no corners).
        auto smoothPath = [](const std::vector<juce::Point<float>>& p) {
            juce::Path path;
            if (p.empty()) return path;
            path.startNewSubPath(p[0]);
            for (size_t i = 1; i + 1 < p.size(); ++i)
                path.quadraticTo(p[i], { (p[i].x + p[i + 1].x) * 0.5f, (p[i].y + p[i + 1].y) * 0.5f });
            path.lineTo(p.back());
            return path;
        };
        // Subtle fill wedge under the ramp.
        {
            juce::Path fill = smoothPath(pts);
            fill.lineTo(pts.back().x, clipBottom);
            fill.lineTo(pts.front().x, clipBottom);
            fill.closeSubPath();
            g.setColour(juce::Colours::white.withAlpha(0.10f * opacity));
            g.fillPath(fill);
        }
        juce::Path line = smoothPath(pts);
        g.setColour(kHalo);
        g.strokePath(line, juce::PathStrokeType(haloW, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
        g.setColour(kLine);
        g.strokePath(line, juce::PathStrokeType(lineW, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
    };

    // Each non-zero fade draws its curve; a zero fade draws its rest line (rises from the edge).
    if (clip.effFadeIn()  > 0 || fadeHandleVisible(clip, 0))
        drawRamp(clip.effFadeIn(),  fadeHandlePos(clip, 0), +1);  // fade-in ramps up from the left edge
    if (clip.effFadeOut() > 0 || fadeHandleVisible(clip, 1))
        drawRamp(clip.effFadeOut(), fadeHandlePos(clip, 1), -1);  // fade-out ramps up from the right edge

    // The handle dots sit on top of the lines.
    drawFadeHandleDots(g, clip, clipIndex, opacity);
}

// Draw the fade handle DOTS (length 0/1 + mid curve 2/3) in this waveform's
// coordinate space. Split out of drawFade so FadeDotOverlay can render them on top of everything
// (over the track-controls column) via a coordinate transform; the waveform itself no longer draws
// them. Only meaningful for the clip currently being fade-edited.
void WaveformComponent::drawFadeHandleDots(juce::Graphics& g, const AudioClip& clip, int clipIndex,
                                           float opacity) {
    if (clipIndex != fadeEditClipIndex) return;
    if (clip.data.empty()) return;

    // Length dots — BOLD: a dark halo for contrast on bright waveforms, a bold white fill, and a
    // crisp outline (accent while dragging).
    for (int h = 0; h < 2; ++h) {
        if (!fadeHandleVisible(clip, h)) continue;   // hide a zero rest dot that collides with the other fade
        auto c = fadeHandlePos(clip, h);
        bool active = (h == fadeDragHandle) || (h == fadeHoveredHandle);
        float r = active ? (kFadeHandleR + 2.0f) : kFadeHandleR;
        g.setColour(juce::Colours::black.withAlpha(0.6f * opacity));
        g.fillEllipse(c.x - r - 1.5f, c.y - r - 1.5f, (r + 1.5f) * 2.0f, (r + 1.5f) * 2.0f);
        g.setColour(juce::Colours::white.withAlpha(opacity));
        g.fillEllipse(c.x - r, c.y - r, r * 2.0f, r * 2.0f);
        g.setColour((active ? currentAccentColor.brighter(0.3f) : juce::Colours::black).withAlpha(0.85f * opacity));
        g.drawEllipse(c.x - r, c.y - r, r * 2.0f, r * 2.0f, active ? 2.5f : 1.5f);
    }

    // Mid curve dots (handles 2/3): a smaller ACCENT-filled dot sitting on each fade's midpoint —
    // distinct from the white length dots — that you drag up/down to bend the curve.
    for (int h = 2; h < 4; ++h) {
        if (!fadeHandleVisible(clip, h)) continue;   // no fade / too narrow to shape -> no mid dot
        auto c = fadeHandlePos(clip, h);
        bool active = (h == fadeDragHandle) || (h == fadeHoveredHandle);
        float r = (active ? (kFadeHandleR + 1.0f) : kFadeHandleR) - 2.0f;   // a touch smaller than the length dots
        g.setColour(juce::Colours::black.withAlpha(0.6f * opacity));
        g.fillEllipse(c.x - r - 1.5f, c.y - r - 1.5f, (r + 1.5f) * 2.0f, (r + 1.5f) * 2.0f);
        g.setColour((active ? currentAccentColor.brighter(0.4f) : currentAccentColor).withAlpha(opacity));
        g.fillEllipse(c.x - r, c.y - r, r * 2.0f, r * 2.0f);
        g.setColour(juce::Colours::white.withAlpha(0.9f * opacity));
        g.drawEllipse(c.x - r, c.y - r, r * 2.0f, r * 2.0f, active ? 2.5f : 1.5f);
    }
}
