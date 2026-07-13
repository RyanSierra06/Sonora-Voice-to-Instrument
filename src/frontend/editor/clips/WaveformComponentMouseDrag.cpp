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

void WaveformComponent::mouseDrag(const juce::MouseEvent& e) {
    if (recording) return;

    // PRIORITY 0: Per-note pitch drag (vertical = pitch). Updates the note live for
    // visual feedback; the actual re-render is queued on release.
    if (noteDragIndex >= 0 && noteEditClipIndex >= 0) {
        if (!clips || noteEditClipIndex >= static_cast<int>(clips->size())) {
            noteDragIndex = -1;
            return;
        }
        const auto& clip = (*clips)[noteEditClipIndex];
        if (noteDragIndex >= static_cast<int>(clip.detectedNotes.size())) {
            noteDragIndex = -1;
            return;
        }
        // Dead zone: a press-with-jitter is a LISTEN, not an edit. Until the cursor moves
        // deliberately in Y, don't touch the note at all (no onNoteEdited call -> no undo
        // snapshot, no re-render on release; the mouseDown audition keeps ringing).
        if (!noteDragEngaged) {
            const int deadZone = (e.getLengthOfMousePress() >= kNoteHoldEngageMs)
                               ? kNoteHoldDeadZonePx : kNoteDragDeadZonePx;
            if (std::abs(e.y - noteDragGrabY) <= deadZone) return;
            noteDragEngaged = true;
        }
        float clipHeight = getHeight() - 4.0f;
        int lo = 0, hi = 127;
        noteEditPitchRange(clip, lo, hi);
        // Pitch moves as a DELTA from the note's own pitch, anchored at the press Y — never
        // snapped to the cursor's absolute pitch row, so an off-center grab can't re-pitch the
        // note by itself: moving one row = one semitone, from wherever the note already was.
        // (Both noteYToPitch calls are effective-domain, so the window's octave/semitone shift
        // cancels in the delta; the clamp converts the effective window back to the unshifted
        // midiPitch domain, mirroring the old "- totalNoteShiftSemis()" mapping.)
        const int deltaRows = noteYToPitch(e.y, lo, hi, 2.0f, clipHeight)
                            - noteYToPitch(noteDragGrabY, lo, hi, 2.0f, clipHeight);
        const int S = clip.totalNoteShiftSemis();
        const int newPitch = juce::jlimit(lo - S, hi - S, noteDragGrabPitch + deltaRows);
        if (onNoteEdited)
            onNoteEdited(noteEditClipIndex, noteDragIndex, newPitch, true /*isDragging*/);
        repaint();
        return;
    }

    // PRIORITY 0: Volume-envelope breakpoint dragging (highest priority). A negative index is a
    // "pinned" window-edge grab (kEnvEdgeLeft/Right) from a cut section with no real edge point.
    if (envelopeDragPointIndex != -1 && envelopeEditClipIndex >= 0) {
        if (!clips || envelopeEditClipIndex >= static_cast<int>(clips->size())) {
            envelopeDragPointIndex = -1;
            envelopeDragNeedsBake = false;
            envelopeEdgeDrag = 0;
            envelopeEdgeSpawned = false;
            return;
        }
        const auto& clip = (*clips)[envelopeEditClipIndex];
        float clipHeight = getHeight() - 4.0f;
        int W0 = clip.dataSrcOffset;
        int W1 = clip.dataSrcOffset + std::max(0, static_cast<int>(clip.data.size()) - 1);

        // ===== Edge-dot gesture (reversible). Grabbing a window-edge dot (seeded endpoint at W0/W1,
        // or a pinned cut edge): pull INWARD past SPAWN_PX -> spawn a NEW independent dot at the
        // cursor and drag it (edge left where it is); push that dot back within DELETE_PX of the edge
        // -> delete it and drag the edge dot itself. Up/down at the edge (within ADJUST_PX) adjusts
        // the edge's own height in place; the ADJUST..SPAWN dead zone freezes the edge so a pull-out
        // can't drag it along. The edge point is its own source of truth (no captured "anchor" to go
        // stale), so wherever you leave it is where it stays when you pull back out — no jump. =====
        if (envelopeEdgeDrag != 0) {
            const bool leftEdge = (envelopeEdgeDrag == 1);
            const int  edgeOff  = leftEdge ? W0 : W1;
            const float clipStartX = clip.startPosition * PIXELS_PER_SAMPLE;
            const float clipEndX   = clipStartX + clip.getRenderLength() * PIXELS_PER_SAMPLE;
            // Three zones by how far the cursor is inside the edge. Hysteresis (spawn 8 / delete 4)
            // stops a dot parked at the boundary from flickering; the ADJUST..SPAWN dead zone freezes
            // the edge so a pull-out sweeping through it can't drag the edge along.
            const float ADJUST_PX = 4.0f;   // within this of the edge -> the drag adjusts the edge's height
            const float SPAWN_PX  = 8.0f;   // past this -> spawn a new inner dot
            const float DELETE_PX = 4.0f;   // (State B) back within this of the edge -> delete it, drag the edge
            const float inwardPx = leftEdge ? (e.x - clipStartX) : (clipEndX - e.x);
            const float newGain  = envelopeYToGain(e.y, 2.0f, clipHeight);

            // Resolve envelopeDragPointIndex to the real edge point. For a pinned/cut edge that means
            // baking the in-window section first (a seeded endpoint already is a real point).
            auto resolveEdgeIndex = [&]() -> int {
                if (envelopeDragNeedsBake) {
                    if (onEnvelopeChange) {
                        onEnvelopeChange(envelopeEditClipIndex, leftEdge ? 0 : 1, 0, 0.0f, 4 /*bake*/, true);
                        envelopeGestureDirty = true;   // bake mutates the envelope
                    }
                    envelopeDragNeedsBake = false;
                }
                for (int i = 0; i < static_cast<int>(clip.volumeEnvelope.size()); ++i)
                    if (clip.volumeEnvelope[i].sampleOffset == edgeOff) return i;
                return -1;
            };

            // Defensive: nominally in State B but the tracked dot IS the edge point itself
            // (a stale flag from a dead gesture, or index aliasing) -> drop back to State A.
            // The edge dot must never be dragged off the edge, however this state was reached.
            if (envelopeEdgeSpawned
                && envelopeDragPointIndex >= 0
                && envelopeDragPointIndex < static_cast<int>(clip.volumeEnvelope.size())
                && clip.volumeEnvelope[envelopeDragPointIndex].sampleOffset == edgeOff)
                envelopeEdgeSpawned = false;

            if (!envelopeEdgeSpawned) {
                // ---- State A: dragging the EDGE dot itself ----
                if (envelopeDragPointIndex < 0) {   // sentinel (pinned) -> materialize + resolve
                    envelopeDragPointIndex = resolveEdgeIndex();
                    if (envelopeDragPointIndex < 0) return;
                    envelopeSelectedPointIndex = envelopeDragPointIndex;
                }
                if (inwardPx > SPAWN_PX) {
                    // SPAWN a new dot at the cursor and hand the drag off to it. The edge is left
                    // exactly where it is (frozen in the dead zone below), so it never jumps.
                    int addOffset = juce::jlimit(W0, W1, envelopeXToOffset(clip, e.x));
                    addOffset = leftEdge ? std::max(addOffset, W0 + 1) : std::min(addOffset, W1 - 1);
                    if (onEnvelopeChange) {
                        onEnvelopeChange(envelopeEditClipIndex, -1, addOffset, newGain, 1 /*add*/, true);
                        envelopeGestureDirty = true;
                    }
                    // Resolve the new dot DETERMINISTICALLY by its offset (never accidentally the
                    // edge point), so the merge below always deletes the right dot — no residual.
                    envelopeDragPointIndex = -1;
                    for (int i = 0; i < static_cast<int>(clip.volumeEnvelope.size()); ++i)
                        if (clip.volumeEnvelope[i].sampleOffset == addOffset) { envelopeDragPointIndex = i; break; }
                    if (envelopeDragPointIndex < 0) return;
                    envelopeSelectedPointIndex = envelopeDragPointIndex;
                    envelopeEdgeSpawned = true;
                } else if (inwardPx <= ADJUST_PX) {
                    // At the edge: adjust the edge dot's own height, X-locked to the edge. This is
                    // the ONLY place the edge moves, so wherever you leave it is where it stays.
                    if (onEnvelopeChange) {
                        onEnvelopeChange(envelopeEditClipIndex, envelopeDragPointIndex, edgeOff, newGain,
                                         0 /*move*/, true);
                        envelopeGestureDirty = true;
                    }
                }
                // else: dead zone (ADJUST..SPAWN) -> freeze the edge (do nothing).
            } else {
                // ---- State B: dragging the SPAWNED inner dot ----
                if (inwardPx < DELETE_PX) {
                    // Push back onto the edge -> delete the spawned dot and revert to dragging the
                    // edge dot itself, which now follows the cursor. Always removes the tracked dot,
                    // so there is never a residual / two dots at the edge.
                    if (onEnvelopeChange && envelopeDragPointIndex >= 0
                        && envelopeDragPointIndex < static_cast<int>(clip.volumeEnvelope.size())) {
                        onEnvelopeChange(envelopeEditClipIndex, envelopeDragPointIndex, 0, 0.0f,
                                         2 /*delete*/, true);
                        envelopeGestureDirty = true;
                    }
                    envelopeEdgeSpawned = false;
                    envelopeDragPointIndex = -1;
                    for (int i = 0; i < static_cast<int>(clip.volumeEnvelope.size()); ++i)
                        if (clip.volumeEnvelope[i].sampleOffset == edgeOff) { envelopeDragPointIndex = i; break; }
                    if (envelopeDragPointIndex < 0) {
                        // Edge point missing (shouldn't happen post-bake): fall back to the pinned
                        // sentinel so the gesture stays ALIVE — the next event re-materializes it
                        // via resolveEdgeIndex(). A dead drag (-1) would skip the final mouseUp
                        // commit and leave the audible envelope out of sync with the dots.
                        envelopeDragPointIndex = leftEdge ? kEnvEdgeLeft : kEnvEdgeRight;
                        envelopeDragNeedsBake = true;
                        return;
                    }
                    envelopeSelectedPointIndex = envelopeDragPointIndex;
                    if (onEnvelopeChange) {
                        onEnvelopeChange(envelopeEditClipIndex, envelopeDragPointIndex, edgeOff, newGain,
                                         0 /*move*/, true);
                        envelopeGestureDirty = true;
                    }
                } else {
                    // Drag the new dot normally, clamped strictly between its neighbors.
                    if (envelopeDragPointIndex < 0
                        || envelopeDragPointIndex >= static_cast<int>(clip.volumeEnvelope.size())) return;
                    int lo = W0, hi = W1;
                    if (envelopeDragPointIndex > 0)
                        lo = clip.volumeEnvelope[envelopeDragPointIndex - 1].sampleOffset + 1;
                    if (envelopeDragPointIndex < static_cast<int>(clip.volumeEnvelope.size()) - 1)
                        hi = clip.volumeEnvelope[envelopeDragPointIndex + 1].sampleOffset - 1;
                    if (hi < lo) hi = lo;
                    int newOffset = juce::jlimit(lo, hi, envelopeXToOffset(clip, e.x));
                    if (onEnvelopeChange) {
                        onEnvelopeChange(envelopeEditClipIndex, envelopeDragPointIndex, newOffset, newGain,
                                         0 /*move*/, true);
                        envelopeGestureDirty = true;
                    }
                }
            }
            repaint();
            if (onEnvelopeVisualChanged) onEnvelopeVisualChanged();
            return;
        }

        if (envelopeDragPointIndex < 0
            || envelopeDragPointIndex >= static_cast<int>(clip.volumeEnvelope.size())) {
            envelopeDragPointIndex = -1;
            return;
        }

        // Dragging an INTERIOR dot onto an edge must MERGE it into the edge dot (never stack a 2nd
        // dot at W0/W1). If this dot is adjacent to an edge and the cursor reached it: delete this
        // dot and move the edge point to this dot's height — it "becomes the edge dot" — then hand
        // off to the reversible edge gesture (State A) so pull-out / push-in keeps working.
        {
            const int   size       = static_cast<int>(clip.volumeEnvelope.size());
            const float clipStartX = clip.startPosition * PIXELS_PER_SAMPLE;
            const float clipEndX   = clipStartX + clip.getRenderLength() * PIXELS_PER_SAMPLE;
            const float MERGE_PX   = 4.0f;   // matches the edge gesture's DELETE_PX
            const float mergeGain  = envelopeYToGain(e.y, 2.0f, clipHeight);
            int mergeSide = 0;
            if (W1 > W0) {
                if (envelopeDragPointIndex > 0
                    && clip.volumeEnvelope[envelopeDragPointIndex - 1].sampleOffset == W0
                    && (e.x - clipStartX) < MERGE_PX)
                    mergeSide = 1;
                else if (envelopeDragPointIndex < size - 1
                    && clip.volumeEnvelope[envelopeDragPointIndex + 1].sampleOffset == W1
                    && (clipEndX - e.x) < MERGE_PX)
                    mergeSide = 2;
            }
            if (mergeSide != 0) {
                const int edgeOff = (mergeSide == 1) ? W0 : W1;
                if (onEnvelopeChange) {
                    onEnvelopeChange(envelopeEditClipIndex, envelopeDragPointIndex, 0, 0.0f, 2 /*delete*/, true);
                    envelopeGestureDirty = true;
                }
                int edgeIdx = -1;
                for (int i = 0; i < static_cast<int>(clip.volumeEnvelope.size()); ++i)
                    if (clip.volumeEnvelope[i].sampleOffset == edgeOff) { edgeIdx = i; break; }
                if (edgeIdx < 0) { envelopeDragPointIndex = -1; return; }
                if (onEnvelopeChange)
                    onEnvelopeChange(envelopeEditClipIndex, edgeIdx, edgeOff, mergeGain, 0 /*move*/, true);
                envelopeDragPointIndex     = edgeIdx;
                envelopeSelectedPointIndex = edgeIdx;
                envelopeEdgeDrag           = mergeSide;   // hand off to the reversible edge gesture
                envelopeEdgeSpawned        = false;
                repaint();
                if (onEnvelopeVisualChanged) onEnvelopeVisualChanged();
                return;
            }
        }

        // X -> original-audio-domain offset, clamped strictly between neighbors so the list
        // stays sorted without re-indexing (endpoints clamp to the visible window [W0, W1]).
        int lo = W0, hi = W1;
        if (envelopeDragPointIndex > 0)
            lo = clip.volumeEnvelope[envelopeDragPointIndex - 1].sampleOffset + 1;
        if (envelopeDragPointIndex < static_cast<int>(clip.volumeEnvelope.size()) - 1)
            hi = clip.volumeEnvelope[envelopeDragPointIndex + 1].sampleOffset - 1;
        if (hi < lo) hi = lo;
        int newOffset = juce::jlimit(lo, hi, envelopeXToOffset(clip, e.x));
        float newGain = envelopeYToGain(e.y, 2.0f, clipHeight);

        // A sealed edge dot (a seal sits one sample outside it) is anchored to the window edge:
        // keep it X-fixed so only its gain moves. This preserves the frozen-outside invariant and
        // keeps bake idempotent (no X-drift -> no duplicate end points). Non-sealed points (e.g. a
        // fresh clip's seeded endpoints, or user-added interior dots) move freely as before.
        {
            const int curOff = clip.volumeEnvelope[envelopeDragPointIndex].sampleOffset;
            const bool sealedLeft  = (curOff == W0) && envelopeDragPointIndex > 0
                && clip.volumeEnvelope[envelopeDragPointIndex - 1].sampleOffset == W0 - 1;
            const bool sealedRight = (curOff == W1)
                && envelopeDragPointIndex < static_cast<int>(clip.volumeEnvelope.size()) - 1
                && clip.volumeEnvelope[envelopeDragPointIndex + 1].sampleOffset == W1 + 1;
            if (sealedLeft || sealedRight) newOffset = curOff;
        }

        if (onEnvelopeChange) {
            onEnvelopeChange(envelopeEditClipIndex, envelopeDragPointIndex, newOffset, newGain,
                             0 /*move*/, true);
            envelopeGestureDirty = true;
        }
        repaint();
        return;
    }

    // PRIORITY 0: Fade dot dragging. Length dots (0/1): X -> fade length, Y -> top/completion gain
    // (the dot moves in both axes). Mid dots (2/3): vertical -> curve shape.
    if (fadeDragHandle >= 0 && fadeEditClipIndex >= 0) {
        if (!clips || fadeEditClipIndex >= static_cast<int>(clips->size())) {
            fadeDragHandle = -1;
            return;
        }
        const auto& clip = (*clips)[fadeEditClipIndex];
        const int len = static_cast<int>(clip.data.size());
        // First real drag of a fade with an OFF-SCREEN anchor: BAKE it fully in-window (action 7) so a
        // pinned dot un-sticks and the bottom comes to the corner — re-fitting the shape so there's no
        // jump, and OVERWRITING the off-screen part (a later extend won't re-expand it; extending BEFORE
        // editing still restores it). Re-seed all delta baselines from the baked anchors. (mouseDrag only
        // fires on real movement, never on a click, so a click never bakes.) Skipped while creating.
        if (fadeDragExisted && fadeDragNeedsBake && !fadeDragBaked) {
            if (onFadeChange)
                onFadeChange(fadeEditClipIndex, fadeDragHandle, 0, 7 /*bake cut-off fade in-window*/, true, -1);
            fadeDragBaked = true;
            const bool isIn = (fadeDragHandle == 0 || fadeDragHandle == 2);
            fadeDragOrigInnerBase = isIn ? clip.fadeInEndBase : clip.fadeOutStartBase;
            fadeDragOrigTopGain   = isIn ? clip.fadeInTopGain : clip.fadeOutTopGain;
            fadeDragOrigMidBase   = isIn ? clip.fadeInMidBase : clip.fadeOutMidBase;
            fadeDragOrigMidGain   = isIn ? clip.fadeInMidGain : clip.fadeOutMidGain;
            fadeDragGrabX         = e.x;
            fadeDragGrabGain      = fadeYToGain(static_cast<float>(e.y));
        }
        if (fadeDragHandle >= 2) {
            // Mid dot: VERTICAL-ONLY. Only the gain (Y) is edited, as a DELTA from the grab (click =
            // no-op); the X is locked to the span midpoint by clampFadeIn/OutMid, so the dot can't be
            // dragged left/right and it tracks the top dot.
            const float newMidG = juce::jlimit(0.0f, 1.0f, fadeDragOrigMidGain
                                               + (fadeYToGain(static_cast<float>(e.y)) - fadeDragGrabGain));
            if (onFadeChange)
                onFadeChange(fadeEditClipIndex, fadeDragHandle, 0, 5 /*set mid gain (Y only)*/, true,
                             static_cast<int>(std::lround(newMidG * 1000.0f)));
            repaint();
            return;
        }
        // Length dot. Y -> completion (top) gain as a DELTA from the grab (click = unchanged top); X ->
        // the inner anchor. Creating from a rest dot stays absolute; editing an existing fade is delta.
        // MAGNET: as the completion nears its outer edge (within a dot radius) snap it to a straight
        // vertical rest DURING the drag (not just on release), so a fast move-back never looks tilted.
        const int topMilli = juce::jlimit(0, 1000, static_cast<int>(std::lround(
            (fadeDragOrigTopGain + (fadeYToGain(static_cast<float>(e.y)) - fadeDragGrabGain)) * 1000.0f)));
        const double pxPerSample = clip.renderScale() * (120.0 / 44100.0);
        const int magnet = (pxPerSample > 1e-9) ? static_cast<int>(std::ceil(kFadeHandleR / pxPerSample)) : 0;
        // Dispatch on the CURRENT fade state, not just the grab snapshot: if the magnet collapsed the
        // fade (dragged off/near its edge), keep the held drag live by RE-CREATING via the create path
        // when we come back onto the clip — no re-click needed.
        const bool existsNow = (fadeDragHandle == 0) ? clip.hasFadeIn() : clip.hasFadeOut();
        if (!fadeDragExisted || !existsNow) {
            // Creating a fade from a rest dot: anchor the start to the window edge (absolute, action 0).
            const int visOff = juce::jlimit(0, std::max(0, len), envelopeXToOffset(clip, e.x) - clip.dataSrcOffset);
            int newLen = std::max(0, (fadeDragHandle == 0) ? visOff : (len - visOff));
            if (newLen < magnet) newLen = 0;   // snap to a straight rest near the edge
            if (onFadeChange)
                onFadeChange(fadeEditClipIndex, fadeDragHandle, newLen, 0 /*create: length+top*/, true, topMilli);
        } else {
            // Move the INNER (completion) base by the cursor's DELTA (base samples), preserving the OUTER
            // (possibly off-screen) anchor — click is a no-op and a cut-off fade edits 1:1 / subtly.
            const int delta = envelopeXToOffset(clip, e.x) - envelopeXToOffset(clip, fadeDragGrabX);
            int newInnerBase = fadeDragOrigInnerBase + delta;
            if (fadeDragHandle == 0) { if (newInnerBase - clip.fadeInStartBase < magnet) newInnerBase = clip.fadeInStartBase; }
            else                     { if (clip.fadeOutEndBase - newInnerBase < magnet) newInnerBase = clip.fadeOutEndBase; }
            if (onFadeChange)
                onFadeChange(fadeEditClipIndex, fadeDragHandle, newInnerBase, 6 /*set inner base+top*/, true, topMilli);
        }
        repaint();
        return;
    }

    // PRIORITY 1: Handle resize if we're resizing a clip (resize takes priority over drag)
    if (resizingClipIndex >= 0) {
        if (!clips || resizingClipIndex < 0 || resizingClipIndex >= static_cast<int>(clips->size())) {
            resizingClipIndex = -1;
            setMouseCursor(juce::MouseCursor::NormalCursor);
            return;
        }
        
        const auto& clip = (*clips)[resizingClipIndex];
        if (clip.data.empty()) {
            resizingClipIndex = -1;
            setMouseCursor(juce::MouseCursor::NormalCursor);
            return;
        }
        
        // Calculate new position based on mouse X
        int rawSamplePosition = static_cast<int>(e.x / PIXELS_PER_SAMPLE);
        rawSamplePosition = std::max(0, rawSamplePosition);
        
        // CRITICAL: Add smoothing to prevent glitching when pulling fast or hitting limits
        // This smooths the mouse input to prevent rapid oscillations
        int positionDelta = rawSamplePosition - lastResizePosition;
        
        // Apply smoothing factor - stronger smoothing for left edge to prevent glitching
        const float RESIZE_SMOOTHING = 0.5f; // 50% smoothing (adjusts responsiveness)
        smoothedResizePosition = lastResizePosition + static_cast<int>(positionDelta * RESIZE_SMOOTHING);
        
        // Update last position
        lastResizePosition = smoothedResizePosition;
        
        // Use smoothed position for calculations
        int newSamplePosition = smoothedResizePosition;
        newSamplePosition = std::max(0, newSamplePosition);
        
        int newStartPosition = originalResizeStartPosition;
        int newLength = originalResizeLength;
        
        // Get resize edge from member variable
        bool isRightEdge = resizeEdge;
        
        // WaveformComponent calculates approximate bounds - onClipResize handles actual extension logic
        // We allow a wide range here to enable extension, and onClipResize will clamp to proper limits
        
        // Mouse positions/spans above are in timeline (render) samples, but onClipResize
        // works in base-`data` samples. They coincide only at speed 1.0; convert span ->
        // base with ×playbackSpeed (no-op when speed is normal).
        const double sp = clip.playbackSpeed;
        const int originalResizeRenderLen =
            static_cast<int>(std::lround(originalResizeLength / sp));  // timeline span at resize start
        if (isRightEdge) {
            // RIGHT EDGE: Start stays same, end follows mouse
            int currentStart = clip.startPosition;
            int newEndPosition = newSamplePosition;
            int newRenderLen = newEndPosition - currentStart;             // timeline samples
            newLength = static_cast<int>(std::lround(newRenderLen * sp)); // -> base samples

            // Allow wide range for extension - onClipResize will clamp to maxExtendableLength
            // Use original length if available, otherwise allow 2x current length for extension
            int maxLength = clip.hasOriginalState() ? clip.getOriginalLength() : originalResizeLength * 2;
            newLength = std::max(1, std::min(maxLength, newLength));
            newStartPosition = currentStart; // Start doesn't change
        } else {
            // LEFT EDGE: Start follows mouse, end stays fixed
            // CRITICAL: Must respect collapsed right side - never extend past baseline length
            // The right side should stay fixed at originalResizeStartPosition + render span.
            int fixedEnd = originalResizeStartPosition + originalResizeRenderLen;  // timeline

            // Allow wide range for extension - onClipResize will handle boundary enforcement
            int maxLength = clip.hasOriginalState() ? clip.getOriginalLength() : originalResizeLength * 2;  // base
            int maxRenderLen = static_cast<int>(std::lround(maxLength / sp));        // timeline span
            int minStart = std::max(0, fixedEnd - maxRenderLen);

            // New start position from mouse (timeline)
            newStartPosition = newSamplePosition;
            newStartPosition = std::max(minStart, std::min(fixedEnd - 1, newStartPosition));

            // Calculate length from fixed end (timeline span -> base samples)
            int newRenderLen = fixedEnd - newStartPosition;
            newLength = std::max(1, static_cast<int>(std::lround(newRenderLen * sp)));
        }

        // Notify parent of resize - pass the resizeEdge information
        if (onClipResize) {
            try {
                onClipResize(resizingClipIndex, newStartPosition, newLength, true, resizeEdge);
            } catch (...) {
                // If callback fails, reset state
                resizingClipIndex = -1;
                setMouseCursor(juce::MouseCursor::NormalCursor);
            }
        }
        
        // Keep resize cursor during drag
        setMouseCursor(juce::MouseCursor::LeftRightResizeCursor);
        repaint();
        return;
    }

    // PRIORITY 2: Check if we have a pending drag that's ready to start.
    // Only proceed if we're NOT resizing.
    if (pendingDragClipIndex >= 0 && !dragReady && resizingClipIndex < 0) {
        // Safety check: ensure clips pointer is still valid
        if (!clips || pendingDragClipIndex < 0 || pendingDragClipIndex >= static_cast<int>(clips->size())) {
            // Invalid state, reset
            pendingDragClipIndex = -1;
            dragReady = false;
            return;
        }

        // Start moving once the user actually drags the clip body a little bit.
        const int DRAG_THRESHOLD_PIXELS = 6;
        int dragDistance = std::abs(e.x - dragStartX);

        try {
            if (dragDistance >= DRAG_THRESHOLD_PIXELS) {
                dragReady = true;
                draggingClipIndex = pendingDragClipIndex;
                
                // Set cursor to indicate dragging
                setMouseCursor(juce::MouseCursor::DraggingHandCursor);
                
                // Notify parent that dragging started
                if (onClipDrag) {
                    try {
                        onClipDrag(draggingClipIndex, dragPosition, true);
                    } catch (...) {
                        // If callback fails, reset drag state
                        draggingClipIndex = -1;
                        pendingDragClipIndex = -1;
                        dragReady = false;
                        setMouseCursor(juce::MouseCursor::NormalCursor);
                        return;
                    }
                }
                
                repaint();
            } else {
                // Still below the drag threshold - treat this like a click/selection for now.
                repaint();
                return;
            }
        } catch (...) {
            // If time calculation fails, reset state
            pendingDragClipIndex = -1;
            dragReady = false;
            return;
        }
    }
    
    // Only proceed with drag if we're actually dragging and NOT resizing
    if (draggingClipIndex < 0 || resizingClipIndex >= 0) {
        return;
    }

    // Safety check: ensure clips pointer is valid and drag index is valid
    if (!clips || draggingClipIndex < 0 || draggingClipIndex >= static_cast<int>(clips->size())) {
        draggingClipIndex = -1;
        pendingDragClipIndex = -1;
        dragReady = false;
        setMouseCursor(juce::MouseCursor::NormalCursor);
        return;
    }

    // Set cursor to indicate dragging
    setMouseCursor(juce::MouseCursor::DraggingHandCursor);
    
    // Calculate new position based on mouse X
    // Use the offset to maintain the relative position from where the user clicked
    int rawNewPosition = static_cast<int>((e.x - dragOffsetX) / PIXELS_PER_SAMPLE);
    // Clamp to non-negative
    rawNewPosition = std::max(0, rawNewPosition);

    // iMovie-style direct dragging: Clip follows cursor immediately
    // Use proper flag-based initialization (NOT checking for 0 which fails for non-zero start positions)
    if (!smoothedDragInitialized) {
        // First frame of drag - initialize to current mouse position for immediate response
        smoothedDragPosition = rawNewPosition;
        smoothedDragInitialized = true;
    }

    // Very light smoothing for buttery feel without noticeable lag
    // 0.92 = 92% of cursor position + 8% of previous = nearly direct but removes jitter
    const float SMOOTH_FACTOR = 0.92f;
    float smoothedPosFloat = (smoothedDragPosition * (1.0f - SMOOTH_FACTOR)) + (rawNewPosition * SMOOTH_FACTOR);
    int smoothedPosition = static_cast<int>(std::round(smoothedPosFloat));

    // Update positions - clip follows mouse directly
    smoothedDragPosition = smoothedPosition;
    dragPosition = smoothedPosition;
    
    // Notify parent of drag update
    if (onClipDrag) {
        try {
            onClipDrag(draggingClipIndex, dragPosition, true);
        } catch (...) {
            // If callback fails, reset drag state
            draggingClipIndex = -1;
            pendingDragClipIndex = -1;
            dragReady = false;
            setMouseCursor(juce::MouseCursor::NormalCursor);
        }
    }
    
    // Always repaint to show smooth movement
    repaint();
}
