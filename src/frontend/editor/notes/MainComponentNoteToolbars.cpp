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

// ===== NoteShiftToolbar: octave up/down for the per-note editor =====
// Vertical strip hanging off the edited clip's LEFT edge: an up arrow on top, a compact
// "+N" shift readout in the middle, a down arrow on the bottom. Sits over the (dimmed)
// left margin, so it draws a solid rounded backdrop to read clearly.
void MainComponent::NoteShiftToolbar::paint(juce::Graphics& g) {
    // Clip the render to the visible clip band so the strip ducks BEHIND the tracks menu (left),
    // vertical scrollbar (right), ruler+transport (top) and horizontal scrollbar (bottom) as the clip
    // scrolls out — instead of drawing over them. Owner-coord band mapped into this strip's local space.
    g.reduceClipRegion(owner.timelineOverlayBand(0).translated(-getX(), -getY()));
    auto bounds = getLocalBounds().toFloat();
    // Solid drop-shadow + panel chrome so the strip reads over whatever is beneath it.
    g.setColour(juce::Colours::black.withAlpha(0.45f));
    g.fillRoundedRectangle(bounds.translated(0.0f, 1.0f), 8.0f);
    g.setColour(DAWColors::panel.withAlpha(0.98f));
    g.fillRoundedRectangle(bounds, 8.0f);
    g.setColour(DAWColors::border.withAlpha(0.7f));
    g.drawRoundedRectangle(bounds.reduced(0.5f, 0.5f), 8.0f, 1.0f);

    const bool isOct = (mode == Mode::Octave);
    const bool canDown = isOct ? owner.canShiftNotesOctave(-1) : owner.canShiftNotesSemitone(-1);
    const bool canUp   = isOct ? owner.canShiftNotesOctave(+1) : owner.canShiftNotesSemitone(+1);
    int shift = 0;
    if (currentClipIndex >= 0 && currentTrackIndex < owner.tracks.size() &&
        currentClipIndex < static_cast<int>(owner.tracks[currentTrackIndex].clips.size())) {
        const auto& c = owner.tracks[currentTrackIndex].clips[currentClipIndex];
        shift = isOct ? c.noteOctaveShift : c.noteSemitoneShift;
    }

    // Caption at the top so it's clear what the arrows change ("OCT" vs "SEMI").
    const float pad = 4.0f, capH = 15.0f;
    g.setColour(DAWColors::textDim);
    g.setFont(juce::FontOptions().withHeight(10.0f).withStyle("bold"));
    g.drawText(isOct ? "OCT" : "SEMI",
               juce::Rectangle<float>(bounds.getX(), bounds.getY() + pad, bounds.getWidth(), capH),
               juce::Justification::centred, false);

    // Up button (below the caption), readout (middle), down button (bottom).
    const float bw = bounds.getWidth() - 2.0f * pad;
    const float bh = 28.0f;
    upButtonBounds   = { bounds.getX() + pad, bounds.getY() + pad + capH, bw, bh };
    downButtonBounds = { bounds.getX() + pad, bounds.getBottom() - pad - bh, bw, bh };

    auto drawArrow = [&](juce::Rectangle<float> r, bool up, bool enabled, bool hovered) {
        if (enabled && hovered) { g.setColour(DAWColors::buttonHover); g.fillRoundedRectangle(r, 4.0f); }
        g.setColour(!enabled ? DAWColors::textDim.withAlpha(0.3f)
                             : hovered ? owner.getAccentColor() : DAWColors::text);
        const float cx = r.getCentreX(), cy = r.getCentreY(), w = 6.0f, h = 4.0f;
        juce::Path tri;
        if (up) { tri.startNewSubPath(cx - w, cy + h); tri.lineTo(cx, cy - h); tri.lineTo(cx + w, cy + h); }
        else    { tri.startNewSubPath(cx - w, cy - h); tri.lineTo(cx, cy + h); tri.lineTo(cx + w, cy - h); }
        tri.closeSubPath();
        g.fillPath(tri);
    };
    drawArrow(upButtonBounds,   true,  canUp,   upHovered);
    drawArrow(downButtonBounds, false, canDown, downHovered);

    // Compact shift readout between the arrows: "+1" / "0" / "-1".
    auto readArea = juce::Rectangle<float>(bounds.getX(), upButtonBounds.getBottom(),
                                           bounds.getWidth(),
                                           downButtonBounds.getY() - upButtonBounds.getBottom());
    juce::String readout = (shift > 0 ? juce::String("+") : juce::String()) + juce::String(shift);

    // Just the signed value, centered (accent when shifted, dim at 0). Resetting an axis lives
    // in the clip's top reset bar (NoteResetBar), not crammed into this slot.
    g.setColour(shift == 0 ? DAWColors::textDim : owner.getAccentColor());
    g.setFont(juce::FontOptions().withHeight(13.0f).withStyle("bold"));
    g.drawText(readout, readArea, juce::Justification::centred, false);
}

// "On" the strip only within the visible clip band (owner coords). Where the strip is scrolled behind
// the tracks menu / scrollbar / ruler+transport it's clipped away in paint AND transparent to clicks
// here, so presses there fall through to the chrome beneath instead of hitting hidden arrows.
bool MainComponent::NoteShiftToolbar::hitTest(int x, int y) {
    return getLocalBounds().contains(x, y)
        && owner.timelineOverlayBand(0).contains(x + getX(), y + getY());
}

void MainComponent::NoteShiftToolbar::mouseMove(const juce::MouseEvent& e) {
    const bool d = downButtonBounds.contains(e.position);
    const bool u = upButtonBounds.contains(e.position);
    if (d != downHovered || u != upHovered) { downHovered = d; upHovered = u; repaint(); }
}

void MainComponent::NoteShiftToolbar::mouseDown(const juce::MouseEvent& e) {
    // shiftAllNotes* is a no-op (returns false) at the range cap, and refreshes BOTH strips +
    // the reset bar itself, so the buttons self-update.
    const bool isOct = (mode == Mode::Octave);
    if (downButtonBounds.contains(e.position)) {
        if (isOct) owner.shiftAllNotesOctave(-1); else owner.shiftAllNotesSemitone(-1);
        return;
    }
    if (upButtonBounds.contains(e.position)) {
        if (isOct) owner.shiftAllNotesOctave(+1); else owner.shiftAllNotesSemitone(+1);
        return;
    }
}

// Clamped X of the edited clip's right edge (SEMI's left edge), reserving room for BOTH strips
// so the OCT strip never lands on the vertical scrollbar. Shared by the strips and the reset
// bar so all three stay grouped. As the clip's right edge scrolls off, this pins to the right.
int MainComponent::noteStripAnchorX(size_t trackIndex, int clipIndex) {
    const int vScrollW = trackViewport.getVerticalScrollBar().isVisible()
                         ? trackViewport.getScrollBarThickness() : 0;
    const int rightBound = trackViewport.getRight() - vScrollW - 4;  // just left of the scrollbar
    // The anchor holds the LEFT (SEMI) strip; the OCT strip sits one slot to its right.
    const int anchorMax = rightBound - (2 * NoteShiftToolbar::PANEL_WIDTH + NoteShiftToolbar::SLOT_GAP);
    int clipRightX = anchorMax;  // fallback (no waveform): pinned to the right edge of the clips area
    int clipLeftX  = 0;          // fallback: no lower bound when there's no waveform
    if (trackIndex < trackLanes.size() && trackLanes[trackIndex]) {
        if (auto* wf = trackLanes[trackIndex]->getWaveformComponent()) {
            const auto& clip = tracks[trackIndex].clips[clipIndex];
            const float PIXELS_PER_SAMPLE = 120.0f / 44100.0f;
            const int clipStartXc = static_cast<int>(clip.startPosition * PIXELS_PER_SAMPLE);
            const int clipEndXc   = static_cast<int>(
                (clip.startPosition + clip.getRenderLength()) * PIXELS_PER_SAMPLE);
            clipLeftX  = getLocalPoint(wf, juce::Point<int>(clipStartXc, 0)).x;  // clip's LEFT edge
            clipRightX = getLocalPoint(wf, juce::Point<int>(clipEndXc, 0)).x + 4; // just OUTSIDE the right edge
        }
    }
    // Upper clamp keeps it VISIBLE at the right on a long clip; lower clamp (the clip's LEFT edge)
    // stops it detaching to the LEFT of a clip scrolled fully off-screen right — instead it follows
    // the clip's left edge rightward and fades behind the scrollbar. (Off-screen left: clipRightX >
    // clipLeftX, so jmax = clipRightX and it still ducks behind the tracks menu, unchanged.)
    return juce::jmax(clipLeftX, juce::jmin(clipRightX, anchorMax));
}

// Clamped X of the edited clip's right edge, just left of the vertical scrollbar. Unlike
// noteStripAnchorX this reserves NO room for side strips — the envelope/fade "Clear" chip has
// none, so it hugs this edge directly (lands at rightBound on a wide clip, at the clip's actual
// right edge on a narrow one).
int MainComponent::clipRightEdgeX(size_t trackIndex, int clipIndex) {
    const int vScrollW = trackViewport.getVerticalScrollBar().isVisible()
                         ? trackViewport.getScrollBarThickness() : 0;
    const int rightBound = trackViewport.getRight() - vScrollW - 4;  // just left of the scrollbar
    int clipRightX = rightBound;  // fallback (no waveform): pinned to the right edge of the clips area
    if (trackIndex < trackLanes.size() && trackLanes[trackIndex]) {
        if (auto* wf = trackLanes[trackIndex]->getWaveformComponent()) {
            const auto& clip = tracks[trackIndex].clips[clipIndex];
            const float PIXELS_PER_SAMPLE = 120.0f / 44100.0f;
            const int clipEndX = static_cast<int>(
                (clip.startPosition + clip.getRenderLength()) * PIXELS_PER_SAMPLE);
            clipRightX = getLocalPoint(wf, juce::Point<int>(clipEndX, 0)).x + 4;  // just OUTSIDE the right edge
        }
    }
    // Upper (right) clamp only: keep the chip VISIBLE at the right on a long clip. The chip's LEFT
    // edge is separately bounded by clipLeftEdgeX in ClipResetBar::show (so it never draws past the
    // clip's left edge); no left clamp here.
    return juce::jmin(clipRightX, rightBound);
}

int MainComponent::clipLeftEdgeX(size_t trackIndex, int clipIndex) {
    if (trackIndex < trackLanes.size() && trackLanes[trackIndex]) {
        if (auto* wf = trackLanes[trackIndex]->getWaveformComponent()) {
            const auto& clip = tracks[trackIndex].clips[clipIndex];
            const float PIXELS_PER_SAMPLE = 120.0f / 44100.0f;
            const int clipStartX = static_cast<int>(clip.startPosition * PIXELS_PER_SAMPLE);
            return getLocalPoint(wf, juce::Point<int>(clipStartX, 0)).x;  // clip's LEFT edge, owner coords
        }
    }
    return -1000000;  // no waveform: a far-left sentinel so the caller's jmax leaves x unchanged
}

juce::Rectangle<int> MainComponent::timelineOverlayBand(int leftGrace, bool topThroughRuler) const {
    // Left: the menu boundary, EXCEPT when scrolled fully left a 0s clip may overhang it by leftGrace
    // (its edge dot / fade line shows in full) — any scroll pushes it back under the menu.
    const int leftBound  = (trackViewport.getViewPositionX() == 0) ? (TRACK_CONTROLS_WIDTH - leftGrace)
                                                                    : TRACK_CONTROLS_WIDTH;
    // Right: viewport left + content width (getMaximumVisibleWidth excludes the vertical scrollbar).
    const int rightBound = trackViewport.getX() + trackViewport.getMaximumVisibleWidth();
    // Top: normally the lane top (content ducks behind the ruler), with a track-1 grace in front of
    // the ruler while scrolled fully up. topThroughRuler (the reset chips, which float in the ruler
    // band above the clip): keep the top at the transport bottom ALWAYS, so they slide up behind the
    // transport bar through the ruler band gradually instead of vanishing the instant you scroll.
    const int topBound   = topThroughRuler ? TRANSPORT_HEIGHT
                         : ((trackViewport.getViewPositionY() == 0) ? TRANSPORT_HEIGHT
                                                                    : (TRANSPORT_HEIGHT + TIMELINE_HEIGHT));
    // Bottom: viewport top + content height (excludes the horizontal scrollbar).
    const int botBound   = trackViewport.getY() + trackViewport.getMaximumVisibleHeight();
    return { leftBound, topBound, juce::jmax(0, rightBound - leftBound), juce::jmax(0, botBound - topBound) };
}

void MainComponent::NoteShiftToolbar::show(size_t trackIndex, int clipIndex) {
    if (trackIndex >= owner.tracks.size() || clipIndex < 0 ||
        clipIndex >= static_cast<int>(owner.tracks[trackIndex].clips.size())) return;
    currentTrackIndex = trackIndex;
    currentClipIndex = clipIndex;

    // SEMI (slot 0) sits at the clip's right edge; OCT (slot 1) one strip-width to its right.
    // The shared anchor folds in the scroll + scrollbar clamp so the two strips stay grouped.
    const int anchor = owner.noteStripAnchorX(trackIndex, clipIndex);
    int x = anchor + slotIndex * (PANEL_WIDTH + SLOT_GAP);
    int y = owner.getHeight() / 2;
    int stripH = PANEL_HEIGHT;
    if (trackIndex < owner.trackLanes.size() && owner.trackLanes[trackIndex]) {
        if (auto* wf = owner.trackLanes[trackIndex]->getWaveformComponent()) {
            const auto tr = owner.getLocalPoint(wf, juce::Point<int>(0, 0));  // clip top in owner space
            stripH = wf->getHeight() - 4;       // match the clip frame (clipY=2 .. clipHeight)
            y = tr.y + 2;                        // clip-aligned; paint()/hitTest clip it to the lane
        }
    }
    // NOTE: bounds stay CLIP-ALIGNED (no clamp to 0). paint() clips the render to the track-lane band
    // and hitTest() rejects points outside it, so the strip ducks behind the top bar (and the bottom
    // scrollbar) instead of riding over the transport, while its buttons stay clip-aligned.
    setBounds(x, y, PANEL_WIDTH, stripH);
    shown = true;
    setVisible(true);
    toFront(false);  // above the dimming PlayheadOverlay so clicks reach the buttons
    repaint();
}

void MainComponent::NoteShiftToolbar::hide() {
    shown = false;
    downHovered = upHovered = false;
    setVisible(false);
}

void MainComponent::NoteShiftToolbar::refresh() {
    if (shown) repaint();
}

// ===== NoteResetBar: horizontal reset-chip bar at the edited clip's top, next to the rail =====
// Build the chip list for the current clip (one per resettable axis) with text-sized bounds in
// local coords; returns the total bar width. Drives both sizing (show) and drawing (paint).
float MainComponent::NoteResetBar::layoutChips(std::vector<Chip>& out) const {
    out.clear();
    if (currentClipIndex < 0 || currentTrackIndex >= owner.tracks.size() ||
        currentClipIndex >= static_cast<int>(owner.tracks[currentTrackIndex].clips.size()))
        return 0.0f;
    const auto& clip = owner.tracks[currentTrackIndex].clips[currentClipIndex];

    struct Spec { Kind kind; const char* label; bool present; };
    // Left→right: Notes, Semi, Oct — so the Semi/Oct resets line up over the SEMI/OCT strips
    // (Oct rightmost, matching the rail's left→right SEMI, OCT order).
    const Spec specs[] = {
        { Kind::Notes,    "Notes", clip.hasEditedNotes() },
        { Kind::Semitone, "Semi",  clip.noteSemitoneShift != 0 },
        { Kind::Octave,   "Oct",   clip.noteOctaveShift != 0 },
    };
    const juce::Font labelFont(juce::FontOptions().withHeight(12.5f).withStyle("bold"));
    float x = 0.0f;
    for (const auto& s : specs) {
        if (!s.present) continue;
        const float textW = juce::GlyphArrangement::getStringWidth(labelFont, juce::String(s.label));
        const float chipW = 26.0f + textW + 12.0f;  // glyph slot (~26) + text + right pad
        if (!out.empty()) x += CHIP_GAP;
        out.push_back({ s.kind, juce::String(s.label),
                        juce::Rectangle<float>(x, 0.0f, chipW, static_cast<float>(BAR_HEIGHT)) });
        x += chipW;
    }
    return x;
}

void MainComponent::NoteResetBar::paint(juce::Graphics& g) {
    // Clip to the visible clip band so the chips duck behind the tracks menu / scrollbar with the clip.
    // topThroughRuler: they slide up behind the TRANSPORT bar through the ruler band (gradual), so a
    // tiny scroll doesn't instantly hide them.
    g.reduceClipRegion(owner.timelineOverlayBand(0, true).translated(-getX(), -getY()));
    std::vector<Chip> chips;
    layoutChips(chips);
    const juce::Font labelFont(juce::FontOptions().withHeight(12.5f).withStyle("bold"));
    for (int i = 0; i < static_cast<int>(chips.size()); ++i) {
        const auto& c = chips[i];
        const bool hov = (i == hoveredChip);
        // Each chip is its own pill so it reads as a distinct button.
        g.setColour(juce::Colours::black.withAlpha(0.45f));
        g.fillRoundedRectangle(c.bounds.translated(0.0f, 1.0f), 7.0f);
        g.setColour((hov ? DAWColors::buttonHover : DAWColors::panel).withAlpha(0.98f));
        g.fillRoundedRectangle(c.bounds, 7.0f);
        g.setColour(DAWColors::border.withAlpha(0.7f));
        g.drawRoundedRectangle(c.bounds.reduced(0.5f, 0.5f), 7.0f, 1.0f);

        const juce::Colour fg = hov ? owner.getAccentColor() : DAWColors::text;
        // Circular reset arrow on the left (shared, correctly-formed glyph), then the label.
        const float glyph = 20.0f;
        juce::Rectangle<float> glyphBox(c.bounds.getX() + 5.0f,
                                        c.bounds.getCentreY() - glyph * 0.5f, glyph, glyph);
        EffectsPanel::drawResetGlyph(g, glyphBox, fg);

        g.setColour(fg);
        g.setFont(labelFont);
        g.drawText(c.label, c.bounds.withTrimmedLeft(26.0f).withTrimmedRight(6.0f),
                   juce::Justification::centredLeft, false);
    }
}

void MainComponent::NoteResetBar::mouseMove(const juce::MouseEvent& e) {
    std::vector<Chip> chips;
    layoutChips(chips);
    int h = -1;
    for (int i = 0; i < static_cast<int>(chips.size()); ++i)
        if (chips[i].bounds.contains(e.position)) { h = i; break; }
    if (h != hoveredChip) { hoveredChip = h; repaint(); }
}

void MainComponent::NoteResetBar::mouseDown(const juce::MouseEvent& e) {
    // Each reset self-refreshes the bar (the chip drops out / the bar hides once back to default).
    std::vector<Chip> chips;
    layoutChips(chips);
    for (const auto& c : chips) {
        if (!c.bounds.contains(e.position)) continue;
        switch (c.kind) {
            case Kind::Notes:    owner.resetNoteEdits(currentTrackIndex, currentClipIndex); break;
            case Kind::Octave:   owner.resetNoteOctaveShift();   break;
            case Kind::Semitone: owner.resetNoteSemitoneShift(); break;
        }
        return;
    }
}

bool MainComponent::NoteResetBar::hitTest(int x, int y) {
    return getLocalBounds().contains(x, y)
        && owner.timelineOverlayBand(0, true).contains(x + getX(), y + getY());
}

void MainComponent::NoteResetBar::show(size_t trackIndex, int clipIndex) {
    if (trackIndex >= owner.tracks.size() || clipIndex < 0 ||
        clipIndex >= static_cast<int>(owner.tracks[trackIndex].clips.size())) { hide(); return; }
    currentTrackIndex = trackIndex;
    currentClipIndex = clipIndex;

    std::vector<Chip> chips;
    const int totalW = static_cast<int>(std::ceil(layoutChips(chips)));
    if (chips.empty()) { hide(); return; }  // nothing to reset → stay hidden

    // Align the bar's RIGHT edge with the OCT strip's right edge and grow LEFTWARD, floating JUST
    // ABOVE the clip's top edge. Bounds stay CLIP-ANCHORED (no menu/scrollbar/lane clamp) — paint()
    // and hitTest() clip to timelineOverlayBand so the bar tracks the clip and ducks behind the
    // tracks menu / scrollbar / ruler with it, with a track-1 grace in front of the ruler.
    const int anchor = owner.noteStripAnchorX(trackIndex, clipIndex);
    const int rightEdge = anchor + 2 * NoteShiftToolbar::PANEL_WIDTH + NoteShiftToolbar::SLOT_GAP;
    // Bound the chip's LEFT edge by the clip's left edge so a right-aligned chip never draws past it.
    int x = juce::jmax(owner.clipLeftEdgeX(trackIndex, clipIndex), rightEdge - totalW);
    int y = owner.getHeight() / 2;
    if (trackIndex < owner.trackLanes.size() && owner.trackLanes[trackIndex]) {
        if (auto* wf = owner.trackLanes[trackIndex]->getWaveformComponent()) {
            const auto tr = owner.getLocalPoint(wf, juce::Point<int>(0, 0));  // clip top in owner space
            const int GAP = 3;
            y = tr.y + 2 - BAR_HEIGHT - GAP;   // just above the clip's top edge
        }
    }
    setBounds(x, y, totalW, BAR_HEIGHT);
    shown = true;
    setVisible(true);
    toFront(false);  // above the dimming PlayheadOverlay so clicks reach the chips
    repaint();
}

void MainComponent::NoteResetBar::hide() {
    shown = false;
    hoveredChip = -1;
    setVisible(false);
}

void MainComponent::NoteResetBar::refresh() {
    // Re-evaluate which chips apply against the current state, re-anchoring to the same clip.
    if (currentClipIndex >= 0) show(currentTrackIndex, currentClipIndex);
}

// The OCT and SEMI strips are always shown/hidden/refreshed together (they sit side by side
// and each one's enable state depends on the other's shift), so drive them as a pair. The
// reset bar shares the same lifecycle (open/scroll/undo) and is grouped at their left, so
// drive it alongside them.
void MainComponent::showNoteShiftToolbars(size_t trackIndex, int clipIndex) {
    if (noteShiftToolbar)    noteShiftToolbar->show(trackIndex, clipIndex);
    if (noteSemitoneToolbar) noteSemitoneToolbar->show(trackIndex, clipIndex);
    if (noteResetBar)        noteResetBar->show(trackIndex, clipIndex);
}

void MainComponent::hideNoteShiftToolbars() {
    if (noteShiftToolbar)    noteShiftToolbar->hide();
    if (noteSemitoneToolbar) noteSemitoneToolbar->hide();
    if (noteResetBar)        noteResetBar->hide();
}

void MainComponent::refreshNoteShiftToolbars() {
    if (noteShiftToolbar)    noteShiftToolbar->refresh();
    if (noteSemitoneToolbar) noteSemitoneToolbar->refresh();
    if (noteResetBar)        noteResetBar->refresh();
}
