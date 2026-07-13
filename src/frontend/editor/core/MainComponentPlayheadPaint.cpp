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

// PlayheadOverlay implementation
void MainComponent::PlayheadOverlay::paint(juce::Graphics& g) {
    const float PIXELS_PER_SAMPLE = 120.0f / 44100.0f;
    int scrollX = owner.trackViewport.getViewPositionX();

    // MODAL "edit volume" state: dim everything except the clip being edited, and DON'T
    // draw the playhead (it's hidden while editing). Nothing else is drawn in this mode.
    if (owner.isEnvelopeEditing()) {
        g.saveState();
        if (auto* wf = owner.envelopeEditWaveform()) {
            int t = owner.envelopeEditTrack, ci = owner.envelopeEditClipIdx;
            if (wf->isShowing() && t >= 0 && t < static_cast<int>(owner.tracks.size())
                && ci >= 0 && ci < static_cast<int>(owner.tracks[t].clips.size())) {
                const auto& clip = owner.tracks[t].clips[ci];
                int clipX = juce::roundToInt(clip.startPosition * PIXELS_PER_SAMPLE);
                int clipW = juce::roundToInt(clip.getRenderLength() * PIXELS_PER_SAMPLE);
                // The clip box exactly as drawClip draws it (clipStartX, 2, clipWidth,
                // height-4), mapped from the waveform's coords into the overlay's. This
                // handles the lane's reduce(4,6) inset, the 2px clip border, and scroll,
                // so the kept-lit cutout hugs the clip and never bleeds onto the track.
                juce::Rectangle<int> clipBox(clipX, 2, clipW, wf->getHeight() - 4);
                g.excludeClipRegion(getLocalArea(wf, clipBox));
            }
        }
        g.fillAll(juce::Colours::black.withAlpha(0.5f));
        g.restoreState();
        return;
    }

    // MODAL "edit notes" state: same focused dim as the volume editor, hugging the
    // note-edited clip and hiding the playhead.
    if (owner.isNoteEditing()) {
        g.saveState();
        if (auto* wf = owner.noteEditWaveform()) {
            int t = owner.noteEditTrack, ci = owner.noteEditClipIdx;
            if (wf->isShowing() && t >= 0 && t < static_cast<int>(owner.tracks.size())
                && ci >= 0 && ci < static_cast<int>(owner.tracks[t].clips.size())) {
                const auto& clip = owner.tracks[t].clips[ci];
                int clipX = juce::roundToInt(clip.startPosition * PIXELS_PER_SAMPLE);
                int clipW = juce::roundToInt(clip.getRenderLength() * PIXELS_PER_SAMPLE);
                juce::Rectangle<int> clipBox(clipX, 2, clipW, wf->getHeight() - 4);
                g.excludeClipRegion(getLocalArea(wf, clipBox));
            }
        }
        g.fillAll(juce::Colours::black.withAlpha(0.5f));
        g.restoreState();
        return;
    }

    // MODAL "edit fades" state: same focused dim, hugging the fade-edited clip and hiding
    // the playhead.
    if (owner.isFadeEditing()) {
        g.saveState();
        if (auto* wf = owner.fadeEditWaveform()) {
            int t = owner.fadeEditTrack, ci = owner.fadeEditClipIdx;
            if (wf->isShowing() && t >= 0 && t < static_cast<int>(owner.tracks.size())
                && ci >= 0 && ci < static_cast<int>(owner.tracks[t].clips.size())) {
                const auto& clip = owner.tracks[t].clips[ci];
                int clipX = juce::roundToInt(clip.startPosition * PIXELS_PER_SAMPLE);
                int clipW = juce::roundToInt(clip.getRenderLength() * PIXELS_PER_SAMPLE);
                // Push the un-dimmed cutout out just enough to fully light the fade dots straddling
                // the clip's top corners — a snug fit around the lines, not a loose glow. The corner
                // length dots ride the side edges (need a dot's reach left/right); the top dots are
                // dropped kFadeHandleTopPx below the top, so they need only a sliver of top margin.
                const int mx   = static_cast<int>(kFadeHandleR) + 1;   // left/right: cover the corner dots
                const int mTop = 4;                                    // top: dots sit below the edge -> tight
                juce::Rectangle<int> clipBox(clipX - mx, 2 - mTop, clipW + 2 * mx, (wf->getHeight() - 4) + mTop);
                g.excludeClipRegion(getLocalArea(wf, clipBox));
            }
        }
        g.fillAll(juce::Colours::black.withAlpha(0.5f));
        g.restoreState();
        return;
    }

    // Calculate playhead screen position relative to this overlay
    float playheadPixelX = (owner.playheadPosition * PIXELS_PER_SAMPLE) - scrollX + 4; // 4px margin

    // Only draw if playhead is visible
    if (playheadPixelX >= 0 && playheadPixelX <= getWidth()) {
        // Draw the playhead line
        g.setColour(owner.getPlayheadColor());
        g.drawLine(playheadPixelX, 0.0f, playheadPixelX, (float)getHeight(), 2.0f);

        // Draw triangle handle at the top (in timeline area)
        juce::Path triangle;
        triangle.addTriangle(playheadPixelX - 6, 2.0f,
                            playheadPixelX + 6, 2.0f,
                            playheadPixelX, 12.0f);
        g.setColour(owner.getPlayheadColor());
        g.fillPath(triangle);
        // Keep the strip-repaint cache in sync with what we ACTUALLY drew (matches
        // repaintPlayheadStrip's cast), so a full repaint here can't leave the next strip erasing
        // a stale X (the ghost). -100000 when the playhead isn't drawn (off-screen).
        lastPlayheadPixelX = static_cast<int>(playheadPixelX);
    } else {
        lastPlayheadPixelX = -100000;
    }

    // --- Mass-select overlays -------------------------------------------------
    const int TIMELINE_HEIGHT = 28;
    const int trackStride = MainComponent::TRACK_HEIGHT + 1;
    int scrollY = owner.trackViewport.getViewPositionY();
    juce::Colour accent = owner.getAccentColor();

    // Marquee rubber-band rectangle (content coords -> overlay-local).
    if (owner.marqueeActive) {
        auto toLocal = [&](juce::Point<int> p) {
            return juce::Point<float>((float)(p.x - scrollX + 4),
                                      (float)(p.y - scrollY + TIMELINE_HEIGHT));
        };
        juce::Point<float> a = toLocal(owner.marqueeStart);
        juce::Point<float> b = toLocal(owner.marqueeCurrent);
        juce::Rectangle<float> r(std::min(a.x, b.x), std::min(a.y, b.y),
                                 std::abs(b.x - a.x), std::abs(b.y - a.y));
        g.setColour(accent.withAlpha(0.15f));
        g.fillRect(r);
        g.setColour(accent.withAlpha(0.85f));
        g.drawRect(r, 1.5f);
    }

    // Group-drag ghost: each selected clip drawn at its previewed (offset) location.
    if (owner.groupDragActive) {
        int maxTrackIdx = static_cast<int>(owner.tracks.size()) - 1;
        for (const auto& m : owner.groupDragMembers) {
            size_t t; int idx;
            if (!owner.findClipById(m.clipId, t, idx)) continue;
            const auto& clip = owner.tracks[t].clips[idx];
            int newStart = std::max(0, m.origStart + groupPreviewTimeDelta);
            int newTrack = std::clamp((int)m.srcTrack + groupPreviewTrackDelta, 0, std::max(0, maxTrackIdx));
            float gx = newStart * PIXELS_PER_SAMPLE - scrollX + 4;
            float gw = clip.getRenderLength() * PIXELS_PER_SAMPLE;
            float gy = (float)(newTrack * trackStride - scrollY + TIMELINE_HEIGHT + 8);
            float gh = (float)(MainComponent::TRACK_HEIGHT - 16);
            juce::Rectangle<float> r(gx, gy, gw, gh);
            g.setColour(accent.withAlpha(0.25f));
            g.fillRoundedRectangle(r, 4.0f);
            g.setColour(accent.withAlpha(0.9f));
            g.drawRoundedRectangle(r, 4.0f, 2.0f);
        }
    }

    // --- Count-in countdown ---------------------------------------------------
    // Big centered number over the arrangement while the metronome counts us in.
    if (countInShowing && countInNumber > 0) {
        const float diameter = 120.0f;
        juce::Rectangle<float> circle(0, 0, diameter, diameter);
        circle.setCentre(getWidth() * 0.5f, getHeight() * 0.45f);

        // Soft dark backdrop disc so the number reads over any clip content
        g.setColour(juce::Colours::black.withAlpha(0.55f));
        g.fillEllipse(circle);
        g.setColour(accent.withAlpha(0.9f));
        g.drawEllipse(circle, 3.0f);

        g.setColour(juce::Colours::white);
        g.setFont(juce::FontOptions().withHeight(64.0f).withStyle("bold"));
        g.drawText(juce::String(countInNumber), circle, juce::Justification::centred, false);
    }
}

void MainComponent::PlayheadOverlay::repaintPlayheadStrip() {
    // Count-in / marquee / group-drag paint large dynamic regions — fall back to a full repaint
    // so they animate correctly. The fast strip path is only for steady-state playback, where
    // just the playhead line + triangle move.
    // Count-in / marquee / group-drag paint large dynamic regions — full repaint. Reset the cached
    // X so the next strip repaint can't try to erase a now-stale position (that leaves a ghost line).
    if (countInShowing || owner.marqueeActive || owner.groupDragActive) {
        lastPlayheadPixelX = -100000;
        repaint();
        return;
    }

    const float PIXELS_PER_SAMPLE = 120.0f / 44100.0f;
    const int scrollX = owner.trackViewport.getViewPositionX();
    const int newX = static_cast<int>(owner.playheadPosition * PIXELS_PER_SAMPLE) - scrollX + 4; // matches paint()
    const int H = getHeight();
    // 16px-wide strip per position covers the 2px line and the ±6px triangle handle. Repainting
    // a sub-rect of this transparent overlay only redraws the sliver of clips directly behind it.
    auto strip = [this, H](int x) { repaint(x - 8, 0, 16, H); };
    if (lastPlayheadPixelX != newX) strip(lastPlayheadPixelX); // erase the old line
    strip(newX);                                               // draw the new line
    lastPlayheadPixelX = newX;
}

void MainComponent::PlayheadOverlay::beginMarquee(const juce::MouseEvent& e) {
    const int TIMELINE_HEIGHT = 28;
    int sx = owner.trackViewport.getViewPositionX();
    int sy = owner.trackViewport.getViewPositionY();
    owner.marqueeActive = true;
    owner.marqueeStart = { e.x + sx - 4, e.y - TIMELINE_HEIGHT + sy };
    owner.marqueeCurrent = owner.marqueeStart;
    owner.updateMarqueeSelection();   // replaces any previous selection (zero-size for now)
    dragging = false;
    groupArmed = false;
    repaint();
}
