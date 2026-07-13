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

// ===== Per-note pitch editor coordinate mapping =====
// Note-editor bar height, and the top/bottom margin that keeps an extreme-pitch bar fully
// inside the clip (half the bar height + a little). Shared by the Y-mapping and noteBarRect.
static constexpr float kNoteBarH = 12.0f;

static constexpr float kNoteVMargin = kNoteBarH * 0.5f + 2.0f;

// Leaked on purpose: a static-lifetime juce::Font runs ~Font() -> ~CoreTextTypeface() at
// process exit, AFTER JUCE's graphics is torn down, which std::terminates ("quit
// unexpectedly"). A leaked singleton never runs that dtor, so the app exits cleanly.
static const juce::Font& noteLabelFont() {
    static const juce::Font* f = new juce::Font(juce::FontOptions{9.0f}.withStyle("bold"));
    return *f;
}

// MIDI pitch -> note name (e.g. 60 -> "C4"). Shared by the bar label + width measurement.
static juce::String noteNameStr(int midi) {
    static const char* const NN[12] = {"C","C#","D","D#","E","F","F#","G","G#","A","A#","B"};
    const int pc = ((midi % 12) + 12) % 12;
    return juce::String(NN[pc]) + juce::String(midi / 12 - 1);  // MIDI 60 = C4
}

void WaveformComponent::noteEditPitchRange(const AudioClip& clip, int& lo, int& hi) const {
    // Scale is based ONLY on each note's ORIGINAL detected pitch (detectedPitch), never the
    // edited midiPitch — so the window is fixed for the clip and identical every time the
    // editor opens. This both stops the view re-scaling during a drag (detectedPitch can't
    // change mid-drag) AND prevents octave "creep" (editing a note up an octave can't push
    // the max higher on reopen, which would otherwise let you climb indefinitely).
    int mn = 127, mx = 0;
    for (const auto& n : clip.detectedNotes) {
        mn = std::min(mn, n.detectedPitch);
        mx = std::max(mx, n.detectedPitch);
    }
    if (mn > mx) { mn = 57; mx = 69; }       // default ~A3..A4 when there are no notes
    const int PAD = 12;                       // ~1 octave of headroom each side (the drag limit)
    lo = mn - PAD;
    hi = mx + PAD;
    const int MIN_SPAN = 24;                   // keep a readable spread even for a single-note clip
    if (hi - lo < MIN_SPAN) {
        const int mid = (lo + hi) / 2;
        lo = mid - MIN_SPAN / 2;
        hi = mid + MIN_SPAN / 2;
    }
    // Cap to G0..G6 (MIDI 19..91): the user never needs to drag beyond that.
    const int G0 = 19, G6 = 91;
    lo = juce::jlimit(G0, G6, lo);
    hi = juce::jlimit(G0, G6, hi);
    if (hi <= lo) hi = std::min(G6, lo + 1);
    // Global octave+semitone shift TRANSLATES the window after the clamp — span/shape
    // unchanged, so bars never move; only the labels (and the effective rendered pitch) slide.
    const int S = clip.totalNoteShiftSemis();
    lo += S;
    hi += S;
}

// Vertical band the pitch range maps to: inset from the clip's top/bottom by a margin so a
// note at the extreme pitch sits fully inside the clip instead of clipping its border.
static inline void noteEditYBand(float clipY, float clipHeight, float& topY, float& usableH) {
    topY = clipY + kNoteVMargin;
    usableH = std::max(1.0f, clipHeight - 2.0f * kNoteVMargin);
}

float WaveformComponent::notePitchToY(int pitch, int lo, int hi, float clipY, float clipHeight) const {
    float topY, usableH;
    noteEditYBand(clipY, clipHeight, topY, usableH);
    float frac = static_cast<float>(pitch - lo) / static_cast<float>(std::max(1, hi - lo));
    frac = juce::jlimit(0.0f, 1.0f, frac);
    return topY + usableH * (1.0f - frac);  // high pitch -> top of the inset band
}

int WaveformComponent::noteYToPitch(int y, int lo, int hi, float clipY, float clipHeight) const {
    if (clipHeight < 1.0f) return lo;
    float topY, usableH;
    noteEditYBand(clipY, clipHeight, topY, usableH);
    float frac = 1.0f - (static_cast<float>(y) - topY) / usableH;
    int pitch = lo + static_cast<int>(std::lround(frac * static_cast<float>(hi - lo)));
    // Clamp to the window so a drag can't push a note off-screen or past original ±1 octave
    // (the PAD headroom) / the G0..G6 cap.
    return juce::jlimit(lo, hi, pitch);
}

float WaveformComponent::noteNameWidth(int midiPitch) const {
    return juce::GlyphArrangement::getStringWidth(noteLabelFont(), noteNameStr(midiPitch)) + 9.0f;
}

juce::Rectangle<float> WaveformComponent::noteBarRect(
        const AudioClip& clip, const AudioClip::DetectedNote& n, float minNameWidth,
        int lo, int hi, float clipStartX, float clipEndX, float clipY, float clipHeight) const {
    const int W0 = clip.dataSrcOffset;
    const int W1 = clip.dataSrcOffset + std::max(0, static_cast<int>(clip.data.size()) - 1);
    // The note's TRUE on-screen extent (envelopeOffsetToX folds in renderScale, so this
    // scales with the clip's tempo automatically). Every note is shown at its real length.
    float x0 = envelopeOffsetToX(clip, std::max(n.startOffset, W0));
    float x1 = envelopeOffsetToX(clip, std::min(n.endOffset, W1));
    if (x1 < x0) std::swap(x0, x1);
    x0 = juce::jlimit(clipStartX, clipEndX, x0);
    x1 = juce::jlimit(clipStartX, clipEndX, x1);

    // Floor the width at the note name so the full name always fits. Widen to the right; if
    // that runs past the clip edge, pin the right and shift the left so the name stays inside
    // the clip. No tiling cap — bars at small/close notes may overlap, which is accepted.
    if (x1 - x0 < minNameWidth) {
        x1 = x0 + minNameWidth;
        if (x1 > clipEndX) { x1 = clipEndX; x0 = std::max(clipStartX, clipEndX - minNameWidth); }
    }

    // Effective pitch includes the global octave+semitone shift; since lo/hi were translated by
    // the same amount the +S cancels, leaving the bar's Y identical (geometry frozen on shift).
    const float ny = notePitchToY(n.midiPitch + clip.totalNoteShiftSemis(), lo, hi, clipY, clipHeight);
    return juce::Rectangle<float>(x0, ny - kNoteBarH * 0.5f, std::max(1.0f, x1 - x0), kNoteBarH);
}

int WaveformComponent::getNoteAtPosition(int x, int y, int clipIndex) const {
    if (!clips || clipIndex < 0 || clipIndex >= static_cast<int>(clips->size())) return -1;
    const auto& clip = (*clips)[clipIndex];
    if (clip.detectedNotes.empty()) return -1;

    float clipHeight = getHeight() - 4.0f;
    float clipY = 2.0f;
    int lo = 0, hi = 127;
    noteEditPitchRange(clip, lo, hi);
    const int W0 = clip.dataSrcOffset;
    const int W1 = clip.dataSrcOffset + std::max(0, static_cast<int>(clip.data.size()) - 1);
    const float clipStartX = clip.startPosition * PIXELS_PER_SAMPLE;
    const float clipEndX = (clip.startPosition + clip.getRenderLength()) * PIXELS_PER_SAMPLE;

    int best = -1;
    float bestDist = 1e9f;
    const int nNotes = static_cast<int>(clip.detectedNotes.size());
    for (int i = 0; i < nNotes; ++i) {
        const auto& n = clip.detectedNotes[i];
        if (n.endOffset < W0 || n.startOffset > W1) continue;  // off-window (trimmed)
        // Hit-test the SAME bar the editor draws (true length + name-width floor, frozen
        // pitch row). Every shown note is grabbable; overlaps resolve to the nearest pitch row.
        juce::Rectangle<float> bar = noteBarRect(clip, n, noteNameWidth(n.midiPitch),
                                                 lo, hi, clipStartX, clipEndX, clipY, clipHeight);
        // Generous halo: the bars are small, and a slightly-off click should still grab (and
        // audition) the note. Overlaps stay safe — the nearest pitch row below wins.
        const float XPAD = 6.0f, YPAD = 8.0f;
        if (bar.expanded(XPAD, YPAD).contains(static_cast<float>(x), static_cast<float>(y))) {
            float dist = std::abs(static_cast<float>(y) - bar.getCentreY());
            if (dist < bestDist) { bestDist = dist; best = i; }
        }
    }
    return best;
}

// Move-intent hit test — the companion zone to getNoteAtPosition's listen halo. Only called
// after that halo misses, so the two are mutually exclusive: NEAR the bar = the user wants to
// HEAR the note (grace zone, no re-pitch); clearly ABOVE/BELOW it but still within the bar's
// horizontal span = the user is aiming a new pitch row for it. Nearest bar (by Y) wins among
// X-matching notes; -1 when no bar spans x, keeping "click off a note deselects" reachable.
int WaveformComponent::getNoteMoveTargetAtPosition(int x, int y, int clipIndex) const {
    if (!clips || clipIndex < 0 || clipIndex >= static_cast<int>(clips->size())) return -1;
    const auto& clip = (*clips)[clipIndex];
    if (clip.detectedNotes.empty()) return -1;

    float clipHeight = getHeight() - 4.0f;
    float clipY = 2.0f;
    int lo = 0, hi = 127;
    noteEditPitchRange(clip, lo, hi);
    const int W0 = clip.dataSrcOffset;
    const int W1 = clip.dataSrcOffset + std::max(0, static_cast<int>(clip.data.size()) - 1);
    const float clipStartX = clip.startPosition * PIXELS_PER_SAMPLE;
    const float clipEndX = (clip.startPosition + clip.getRenderLength()) * PIXELS_PER_SAMPLE;

    int best = -1;
    float bestDist = 1e9f;
    const int nNotes = static_cast<int>(clip.detectedNotes.size());
    for (int i = 0; i < nNotes; ++i) {
        const auto& n = clip.detectedNotes[i];
        if (n.endOffset < W0 || n.startOffset > W1) continue;  // off-window (trimmed)
        juce::Rectangle<float> bar = noteBarRect(clip, n, noteNameWidth(n.midiPitch),
                                                 lo, hi, clipStartX, clipEndX, clipY, clipHeight);
        const float XPAD = 6.0f;  // same horizontal halo as getNoteAtPosition
        if (static_cast<float>(x) < bar.getX() - XPAD
            || static_cast<float>(x) > bar.getRight() + XPAD) continue;
        const float dist = std::abs(static_cast<float>(y) - bar.getCentreY());
        if (dist < bestDist) { bestDist = dist; best = i; }
    }
    return best;
}

bool WaveformComponent::isXInNoteEditClip(int x) const {
    if (!clips || noteEditClipIndex < 0 ||
        noteEditClipIndex >= static_cast<int>(clips->size())) return false;
    const auto& clip = (*clips)[noteEditClipIndex];
    if (clip.data.empty()) return false;
    float clipStartX = clip.startPosition * PIXELS_PER_SAMPLE;
    float clipEndX = (clip.startPosition + clip.getRenderLength()) * PIXELS_PER_SAMPLE;
    return x >= clipStartX && x <= clipEndX;
}

// Draw the inline per-note (piano-roll) editor over a clip: one rounded bar per
// detected note at its pitch row, with note-name labels. Only shown for the clip
// currently being note-edited. Mirrors drawVolumeEnvelope's coordinate use.
void WaveformComponent::drawNoteEdits(juce::Graphics& g, const AudioClip& clip, int clipIndex,
                                      float clipStartX, float clipWidth, float opacity) {
    if (clipIndex != noteEditClipIndex) return;  // notes only shown while editing this clip

    float clipHeight = getHeight() - 4.0f;
    float clipY = 2.0f;
    float clipEndX = clipStartX + clipWidth;

    // Slight veil so the note bars read clearly over the waveform underneath.
    g.setColour(juce::Colours::black.withAlpha(0.28f * opacity));
    g.fillRect(clipStartX, clipY, clipWidth, clipHeight);

    if (clip.detectedNotes.empty()) {
        const bool analyzing = (noteAnalyzingFlag && *noteAnalyzingFlag);
        const juce::Rectangle<float> clipRect(clipStartX, clipY, clipWidth, clipHeight);

        if (analyzing) {
            // Animated arc spinner + label, in TrackConversionOverlay's exact visual
            // language (same radius/stroke/backdrop/arc-span), centered as a group.
            // MainComponent's timer advances *noteSpinnerAngle and repaints this lane
            // only while analyzing.
            const float spinnerRadius = juce::jlimit(8.0f, 18.0f, clipHeight * 0.22f);
            const float spinnerStrokeWidth = 2.5f;
            const juce::String label("Analyzing notes...");
            const juce::Font labelFont(juce::FontOptions(12.0f));

            juce::GlyphArrangement glyphs;
            glyphs.addLineOfText(labelFont, label, 0.0f, 0.0f);
            const float textWidth = glyphs.getBoundingBox(0, -1, false).getWidth();
            const float gap = 14.0f;
            const float groupWidth = spinnerRadius * 2.0f + gap + textWidth;

            if (clipWidth >= groupWidth + 12.0f && clipHeight >= spinnerRadius * 2.0f + 4.0f) {
                const float groupLeft = clipRect.getCentreX() - groupWidth * 0.5f;
                const float spinnerCx = groupLeft + spinnerRadius;
                const float spinnerCy = clipRect.getCentreY();
                const float angle = (noteSpinnerAngle ? *noteSpinnerAngle : 0.0f);
                const float twoPi = juce::MathConstants<float>::twoPi;

                juce::Path backdrop;
                backdrop.addEllipse(spinnerCx - spinnerRadius, spinnerCy - spinnerRadius,
                                    spinnerRadius * 2.0f, spinnerRadius * 2.0f);
                g.setColour(juce::Colours::white.withAlpha(0.10f * opacity));
                g.strokePath(backdrop, juce::PathStrokeType(spinnerStrokeWidth));

                juce::Path arc;
                arc.addCentredArc(spinnerCx, spinnerCy, spinnerRadius, spinnerRadius,
                                  0.0f, angle, angle + twoPi * 0.7f, true);
                g.setColour(currentAccentColor.withAlpha(opacity));
                g.strokePath(arc, juce::PathStrokeType(spinnerStrokeWidth, juce::PathStrokeType::curved,
                                                        juce::PathStrokeType::rounded));

                g.setColour(juce::Colours::white.withAlpha(0.85f * opacity));
                g.setFont(labelFont);
                g.drawText(label,
                           juce::Rectangle<float>(spinnerCx + spinnerRadius + gap, clipY,
                                                  textWidth + 4.0f, clipHeight),
                           juce::Justification::centredLeft, false);
                return;
            }
            // Clip too narrow/short for the spinner group: centered text alone.
            g.setColour(juce::Colours::white.withAlpha(0.85f * opacity));
            g.setFont(labelFont);
            g.drawText(label, clipRect, juce::Justification::centred, false);
            return;
        }

        g.setColour(juce::Colours::white.withAlpha(0.6f * opacity));
        g.setFont(juce::Font{juce::FontOptions{11.0f}});
        g.drawText("No notes detected", clipRect, juce::Justification::centred, false);
        return;
    }

    int lo = 0, hi = 127;
    noteEditPitchRange(clip, lo, hi);
    const int W0 = clip.dataSrcOffset;
    const int W1 = clip.dataSrcOffset + std::max(0, static_cast<int>(clip.data.size()) - 1);

    const int nNotes = static_cast<int>(clip.detectedNotes.size());
    // Draw one note's bar at its true length, always with its full name. active = the
    // hovered/dragged note (brighter); drawn last so it sits on top of any overlap.
    const float flashOff = noteShiftFlashOffsetPx();  // transient octave-shift bump (0 when idle)
    auto drawNote = [&](int i, bool active) {
        const auto& n = clip.detectedNotes[i];
        juce::Rectangle<float> bar = noteBarRect(clip, n, noteNameWidth(n.midiPitch),
                                                 lo, hi, clipStartX, clipEndX, clipY, clipHeight);
        if (flashOff != 0.0f) {
            // Nudge in the shift direction, clamped so the bar never crosses the clip frame.
            float cy = juce::jlimit(clipY + kNoteBarH * 0.5f,
                                    clipY + clipHeight - kNoteBarH * 0.5f,
                                    bar.getCentreY() + flashOff);
            bar.setY(cy - kNoteBarH * 0.5f);
        }
        juce::Colour fill = n.edited ? currentAccentColor.brighter(0.2f)
                                     : juce::Colours::white.withAlpha(0.92f);
        if (active) fill = fill.brighter(0.3f);
        g.setColour(juce::Colours::black.withAlpha(0.5f * opacity));
        g.fillRoundedRectangle(bar.expanded(1.0f), 3.0f);
        g.setColour(fill.withAlpha(opacity));
        g.fillRoundedRectangle(bar, 3.0f);
        // Every note ALWAYS shows its full name on the bar (the bar is sized to fit it).
        // Label text carries the global octave+semitone shift; the bar geometry (width floor
        // above) stays on the UNSHIFTED name so it never moves when the shift changes.
        g.setFont(noteLabelFont());
        g.setColour(juce::Colours::black.withAlpha(0.85f * opacity));
        g.drawText(noteNameStr(n.midiPitch + clip.totalNoteShiftSemis()), bar, juce::Justification::centred, false);
    };

    int activeIdx = -1;
    for (int i = 0; i < nNotes; ++i) {
        const auto& n = clip.detectedNotes[i];
        if (n.endOffset < W0 || n.startOffset > W1) continue;  // off-window (fully trimmed)
        if (i == noteDragIndex || i == noteHoveredIndex || i == noteSelectedIndex) { activeIdx = i; continue; }
        drawNote(i, false);
    }
    if (activeIdx >= 0) drawNote(activeIdx, true);  // active note on top

    // While DRAGGING a note, show its name in a black pill above the bar so the pitch is
    // easy to read as you move it up/down. Only during a drag (not hover/idle).
    if (noteDragIndex >= 0 && noteDragIndex < nNotes) {
        const auto& dn = clip.detectedNotes[noteDragIndex];
        if (!(dn.endOffset < W0 || dn.startOffset > W1)) {
            juce::Rectangle<float> bar = noteBarRect(clip, dn, noteNameWidth(dn.midiPitch),
                                                     lo, hi, clipStartX, clipEndX, clipY, clipHeight);
            juce::String label = noteNameStr(dn.midiPitch + clip.totalNoteShiftSemis());
            const float tw = juce::GlyphArrangement::getStringWidth(noteLabelFont(), label) + 10.0f;
            const float th = 14.0f;
            float lx = juce::jlimit(clipStartX + 1.0f, std::max(clipStartX + 1.0f, clipEndX - tw - 1.0f),
                                    bar.getCentreX() - tw * 0.5f);
            float ly = bar.getY() - th - 3.0f;
            if (ly < clipY + 1.0f) ly = bar.getBottom() + 3.0f;  // flip below if no room above
            g.setColour(juce::Colours::black.withAlpha(0.8f * opacity));
            g.fillRoundedRectangle(lx, ly, tw, th, 3.0f);
            g.setColour(juce::Colours::white.withAlpha(opacity));
            g.setFont(noteLabelFont());
            g.drawText(label, juce::Rectangle<float>(lx, ly, tw, th), juce::Justification::centred, false);
        }
    }
}
