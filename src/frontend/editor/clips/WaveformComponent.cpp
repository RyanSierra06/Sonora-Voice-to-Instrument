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

// WaveformComponent implementation
WaveformComponent::WaveformComponent() : waveformColor(DAWColors::waveform), currentAccentColor(DAWColors::accent), recording(false), hoveredClipIndex(-1) {
    setOpaque(true);
    setInterceptsMouseClicks(true, false);
}

int WaveformComponent::getClipIndexAtPosition(int x) const {
    if (!clips) return -1;
    
    // Safety check: handle negative or invalid x values
    if (x < 0) return -1;
    
    try {
        for (int i = 0; i < static_cast<int>(clips->size()); i++) {
            // Safety check: ensure index is valid
            if (i < 0 || i >= static_cast<int>(clips->size())) {
                continue;
            }
            
            const auto& clip = (*clips)[i];
            
            // Safety check: ensure clip has valid data
            if (clip.data.empty()) {
                continue;
            }
            
            // Safety check: ensure startPosition is valid
            if (clip.startPosition < 0) {
                continue;
            }
            
            float clipStartX = clip.startPosition * PIXELS_PER_SAMPLE;
            float clipEndX = (clip.startPosition + clip.getRenderLength()) * PIXELS_PER_SAMPLE;
            
            // Safety check: ensure clipEndX is valid
            if (clipEndX < clipStartX) {
                continue; // Invalid clip bounds
            }
            
            if (x >= clipStartX && x <= clipEndX) {
                return i;
            }
        }
    } catch (...) {
        // If anything fails, return -1
        return -1;
    }
    
    return -1;
}

int WaveformComponent::getClipEdgeAtPosition(int x, int clipIndex) const {
    if (!clips || clipIndex < 0 || clipIndex >= static_cast<int>(clips->size())) {
        return -1; // No edge
    }
    
    const auto& clip = (*clips)[clipIndex];
    if (clip.data.empty()) {
        return -1;
    }
    
    float clipStartX = clip.startPosition * PIXELS_PER_SAMPLE;
    float clipEndX = (clip.startPosition + clip.getRenderLength()) * PIXELS_PER_SAMPLE;
    
    const float EDGE_THRESHOLD = 8.0f; // Pixels from edge to trigger resize
    
    // Check left edge
    if (x >= clipStartX - EDGE_THRESHOLD && x <= clipStartX + EDGE_THRESHOLD) {
        return 0; // Left edge
    }
    
    // Check right edge
    if (x >= clipEndX - EDGE_THRESHOLD && x <= clipEndX + EDGE_THRESHOLD) {
        return 1; // Right edge
    }

    return -1; // No edge
}

bool WaveformComponent::findResizeEdge(int x, int& outClipIndex, int& outEdgeType) const {
    if (!clips) return false;

    const float EDGE_THRESHOLD = 8.0f; // px from an edge to trigger resize (matches body-drag feel)
    const float COINCIDENT_EPS = 0.5f; // edges within this many px count as the same (shared) boundary

    int   bestClip = -1;
    int   bestEdge = -1;
    float bestDist = EDGE_THRESHOLD + 1.0f;

    // Consider one edge as a candidate. Nearest edge wins; for a contested boundary (two
    // coincident edges from adjacent clips) the cursor's side of the boundary decides:
    //   x <= edgeX -> the RIGHT edge (left clip);  x > edgeX -> the LEFT edge (right clip).
    auto consider = [&](int i, int edgeType, float edgeX) {
        float d = std::abs(static_cast<float>(x) - edgeX);
        if (d > EDGE_THRESHOLD) return;
        if (d < bestDist - COINCIDENT_EPS) {
            bestDist = d; bestClip = i; bestEdge = edgeType;
        } else if (bestClip >= 0 && d <= bestDist + COINCIDENT_EPS) {
            int desired = (static_cast<float>(x) <= edgeX) ? 1 /*right edge*/ : 0 /*left edge*/;
            if (edgeType == desired) { bestDist = d; bestClip = i; bestEdge = edgeType; }
        }
    };

    for (int i = 0; i < static_cast<int>(clips->size()); i++) {
        const auto& clip = (*clips)[i];
        if (clip.data.empty() || clip.startPosition < 0) continue;
        float clipStartX = clip.startPosition * PIXELS_PER_SAMPLE;
        float clipEndX = (clip.startPosition + clip.getRenderLength()) * PIXELS_PER_SAMPLE;
        consider(i, 0, clipStartX); // left edge
        consider(i, 1, clipEndX);   // right edge
    }

    if (bestClip < 0) return false;
    outClipIndex = bestClip;
    outEdgeType = bestEdge;
    return true;
}

// Build the full-clip decimated peak envelope (one normalized value per ~half-pixel column),
// with amplitude boost + clip/track volume + the volume envelope baked in — exactly the math
// drawClip used to run per visible point, now precomputed across the whole clip so paint can
// just slice the visible columns. O(clip length) but runs only when the shape changes.
void WaveformComponent::buildClipPeaks(const AudioClip& clip, std::vector<float>& out) const {
    const std::vector<float>& wf = clip.displayWaveform(); // wet shape when effects are on
    const int baseLen = static_cast<int>(wf.size());
    const int totalSamples = clip.getRenderLength();
    if (totalSamples <= 0 || baseLen <= 0) { out.clear(); return; }

    // sp maps a render column -> the right source index whether wf is base- or render-length
    // (see drawClip). envSp maps render->base for the base-domain volume envelope.
    const float sp = static_cast<float>(baseLen) / static_cast<float>(totalSamples);
    const float envSp = clip.isSpeedNormal() ? 1.0f : clip.playbackSpeed;
    const float volScale = clip.clipVolume * trackVolume;
    const float amplitudeBoost = 2.5f; // must match drawClip's visual boost
    // The ~half-pixel decimation grid is anchored to the ABSOLUTE audio position (the trim
    // window's base offset mapped to render samples), NOT to the clip window: a cut/trim then
    // re-windows the SAME columns, so a fragment's peaks are identical to the parent's over
    // the shared audio. A window-anchored grid regroups every column after a split, which
    // visibly "wiggles" spiky material even though the samples and gains are unchanged.
    const double renderPerCol = 0.5 / static_cast<double>(PIXELS_PER_SAMPLE);  // fixed, ~2 cols/pixel
    const double absStart = static_cast<double>(clip.dataSrcOffset) * static_cast<double>(clip.renderScale());
    const long long k0 = static_cast<long long>(std::floor(absStart / renderPerCol));
    const long long k1 = static_cast<long long>(std::floor((absStart + totalSamples - 1) / renderPerCol));
    const int numCols = std::max(1, static_cast<int>(k1 - k0 + 1));
    out.resize(static_cast<size_t>(numCols));

    for (int c = 0; c < numCols; c++) {
        int rA = static_cast<int>(std::lround(std::max(0.0, static_cast<double>(k0 + c) * renderPerCol - absStart)));
        int rB = static_cast<int>(std::lround(std::min(static_cast<double>(totalSamples),
                                                       static_cast<double>(k0 + c + 1) * renderPerCol - absStart)));
        if (rB <= rA) rB = std::min(rA + 1, totalSamples);
        int baseStart = std::min(static_cast<int>(std::lround(rA * sp)), baseLen);
        int baseEnd   = std::min(static_cast<int>(std::lround(rB * sp)), baseLen);
        if (baseEnd <= baseStart) baseEnd = std::min(baseStart + 1, baseLen);
        float peak = 0.0f;
        for (int j = baseStart; j < baseEnd; j++)
            peak = std::max(peak, std::abs(wf[(size_t)j]));
        const int envBaseIdx = static_cast<int>(std::lround(rA * envSp));
        const float envGain = clip.getEnvelopeGainAtPosition(envBaseIdx);
        const float fadeGain = clip.getFadeGainAtPosition(envBaseIdx);
        out[(size_t)c] = std::min(1.0f, peak * amplitudeBoost * volScale * envGain * fadeGain);
    }
}

// Return cached peaks for a clip, rebuilding only when a cheap fingerprint of everything that
// changes the baked shape differs (no per-frame content hashing). Keyed on the displayed shape's
// CONTENT identity: fxRenderedKey (the fxKey() the committed wet was rendered for; 0 when dry, and
// it changes on every effect param change) plus dataFingerprint() for the dry shape. The
// displayWaveform() buffer pointer is NOT reliable here — the full-take commit path updates the
// wet display via fxDisplay.assign(), reusing the same vector buffer (same pointer + size when the
// render length is unchanged), so a same-length effect tweak would otherwise look identical and the
// stale peaks would be served (the post-release waveform revert).
const std::vector<float>& WaveformComponent::ensureClipPeaks(const AudioClip& clip) {
    const std::vector<float>& wf = clip.displayWaveform();
    uint64_t key = 1469598103934665603ull; // FNV offset basis
    auto mix = [&key](uint64_t x) { key = (key ^ x) * 1099511628211ull; };
    mix(clip.fxRenderedKey);          // committed-wet identity (changes per effect param change)
    mix(clip.dataFingerprint());      // dry identity (no-active-effects + in-place normalize/trim)
    mix(static_cast<uint64_t>(reinterpret_cast<uintptr_t>(wf.data())));
    mix(static_cast<uint64_t>(wf.size()));
    mix(static_cast<uint64_t>(static_cast<uint32_t>(clip.getRenderLength())));
    mix(static_cast<uint64_t>(std::lround(clip.clipVolume   * 1000000.0)));
    mix(static_cast<uint64_t>(std::lround(trackVolume       * 1000000.0)));
    mix(static_cast<uint64_t>(std::lround(clip.playbackSpeed * 1000000.0)));
    mix(static_cast<uint64_t>(clip.volumeEnvelopeEnabled ? 1u : 0u));
    mix(static_cast<uint64_t>(clip.volumeEnvelope.size()));
    for (const auto& p : clip.volumeEnvelope) {
        mix(static_cast<uint64_t>(static_cast<uint32_t>(p.sampleOffset)));
        mix(static_cast<uint64_t>(std::lround(p.gain * 1000000.0)));
    }
    mix(static_cast<uint64_t>(static_cast<uint32_t>(clip.dataSrcOffset)));   // fade taper reads through this
    mix(static_cast<uint64_t>(static_cast<uint32_t>(clip.fadeInStartBase)));   // base-domain fade anchors
    mix(static_cast<uint64_t>(static_cast<uint32_t>(clip.fadeInEndBase)));
    mix(static_cast<uint64_t>(static_cast<uint32_t>(clip.fadeOutStartBase)));
    mix(static_cast<uint64_t>(static_cast<uint32_t>(clip.fadeOutEndBase)));
    mix(static_cast<uint64_t>(static_cast<uint32_t>(clip.fadeInMidBase)));   // 2D mid control point (curve shape)
    mix(static_cast<uint64_t>(static_cast<uint32_t>(clip.fadeOutMidBase)));
    mix(static_cast<uint64_t>(static_cast<uint32_t>(std::lround(clip.fadeInMidGain  * 1000.0f))));
    mix(static_cast<uint64_t>(static_cast<uint32_t>(std::lround(clip.fadeOutMidGain * 1000.0f))));
    mix(static_cast<uint64_t>(static_cast<uint32_t>(std::lround(clip.fadeInTopGain   * 1000.0f))));  // completion gains
    mix(static_cast<uint64_t>(static_cast<uint32_t>(std::lround(clip.fadeOutTopGain  * 1000.0f))));
    mix(static_cast<uint64_t>(clip.fxDisplay.size()));

    auto& cp = waveformPeakCache[clip.clipId];
    if (cp.key == key && !cp.peaks.empty()) return cp.peaks;
    cp.key = key;
    buildClipPeaks(clip, cp.peaks);
    return cp.peaks;
}

// Drop cached peaks for clips that have been deleted. setClips() only fires at track creation
// (it holds a pointer to the live vector), so deletions are caught here: when the cache holds
// more entries than there are clips, prune the orphans. No-op in the common case.
void WaveformComponent::pruneClipPeakCache() {
    if (!clips || waveformPeakCache.size() <= clips->size()) return;
    std::unordered_set<uint64_t> live;
    live.reserve(clips->size());
    for (const auto& c : *clips) live.insert(c.clipId);
    for (auto it = waveformPeakCache.begin(); it != waveformPeakCache.end(); )
        it = (live.count(it->first) ? std::next(it) : waveformPeakCache.erase(it));
}

void WaveformComponent::paint(juce::Graphics& g) {
    auto bounds = getLocalBounds().toFloat();

    // Dark background
    g.fillAll(DAWColors::trackBg);
    
    float centerY = bounds.getHeight() / 2.0f;
    
    // Get visible area
    auto visibleArea = g.getClipBounds().toFloat();
    if (visibleArea.isEmpty()) visibleArea = bounds;
    
    // Tempo-driven beat grid (vertical lines only, so lane separation is preserved).
    // Downbeats (bar starts) are slightly stronger; upbeats (other beats) are fainter.
    // Beat 0 == sample 0, matching the bars/beats ruler above and clip start positions.
    const float pixelsPerSecond = 44100.0f * PIXELS_PER_SAMPLE;
    const float pixelsPerBeat = pixelsPerSecond * 60.0f / juce::jmax(1.0f, gridBpm);
    const int beatsPerBar = juce::jmax(1, gridBeatsPerBar);
    int firstBeat = juce::jmax(0, static_cast<int>(visibleArea.getX() / pixelsPerBeat));
    int lastBeat = static_cast<int>(visibleArea.getRight() / pixelsPerBeat) + 1;
    for (int beat = firstBeat; beat <= lastBeat; beat++) {
        float x = beat * pixelsPerBeat;
        bool isDownbeat = (beat % beatsPerBar) == 0;
        g.setColour(DAWColors::border.withAlpha(isDownbeat ? 0.18f : 0.07f));
        g.drawLine(x, 0, x, bounds.getHeight(), 0.5f);
    }
    
    // Center line
    g.setColour(DAWColors::border.withAlpha(0.3f));
    g.drawLine(visibleArea.getX(), centerY, visibleArea.getRight(), centerY, 0.5f);
    
    // Draw all clips - skip the dragged clip if it's being cross-track dragged
    // (it will be drawn on the target track instead)
    AudioClip draggedClip;
    int draggedClipIndex = -1;
    bool hasDraggedClip = false;

    // The clip being resized is also deferred and drawn last, so an extended edge always floats
    // ON TOP of its neighbors (never behind them) — the user must always see the overlap while
    // pulling a side out. Its data/startPosition are already mutated in place by onClipResize.
    int resizeClipToDrawLast = -1;

    // The clip whose tempo is being live-dragged is likewise deferred and drawn last, so a clip
    // stretched longer (slower tempo) floats ON TOP of its right neighbor during the drag.
    int tempoRaiseToDrawLast = -1;

    // Reclaim peak-cache entries for any clips deleted since the last paint (cheap no-op
    // unless the cache outnumbers the live clips).
    pruneClipPeakCache();

    if (clips) {
        for (int i = 0; i < static_cast<int>(clips->size()); i++) {
            // Skip drawing this clip if it's being cross-track dragged
            // Check via callback if this clip is being cross-track dragged
            bool skipDrawing = false;
            if (i == draggingClipIndex && dragPosition >= 0 && isClipCrossTrackDragged) {
                skipDrawing = isClipCrossTrackDragged(i);
            }
            
            if (skipDrawing) {
                // Don't draw - it's being shown on the target track instead
                continue;
            }
            
            if (i == draggingClipIndex && dragPosition >= 0) {
                // Store dragged clip to draw it last (on top)
                draggedClip = (*clips)[i];
                draggedClip.startPosition = dragPosition;
                draggedClipIndex = i;
                hasDraggedClip = true;
            } else if (i == resizingClipIndex && resizingClipIndex >= 0) {
                // Defer the clip being resized so it draws last (on top of its neighbors).
                // (draggingClipIndex and resizingClipIndex are mutually exclusive, so this
                // never collides with the dragged-clip branch above.)
                resizeClipToDrawLast = i;
            } else if (i == tempoRaiseClipIndex && tempoRaiseClipIndex >= 0) {
                // Defer the tempo-stretching clip so it draws last (on top of its right
                // neighbor while the drag grows it over them). Mutually exclusive with the
                // mouse drag/resize gestures above.
                tempoRaiseToDrawLast = i;
            } else {
                // Draw normal clip
                drawClip(g, (*clips)[i], i, 1.0f);
            }
        }
    }

    // Draw dragged clip last so it appears on top
    if (hasDraggedClip) {
        drawClip(g, draggedClip, draggedClipIndex, 1.0f);
    }

    // Draw the resized clip last so a pulled-out edge overlaps neighbors in front, never behind.
    if (resizeClipToDrawLast >= 0 && resizeClipToDrawLast < static_cast<int>(clips->size())) {
        drawClip(g, (*clips)[resizeClipToDrawLast], resizeClipToDrawLast, 1.0f);
    }

    // Draw the tempo-stretching clip last so it floats ON TOP of its right neighbor during a drag.
    if (tempoRaiseToDrawLast >= 0 && tempoRaiseToDrawLast < static_cast<int>(clips->size())) {
        drawClip(g, (*clips)[tempoRaiseToDrawLast], tempoRaiseToDrawLast, 1.0f);
    }

    // Fade in/out editor: the ramp/line + dots are NOT drawn here anymore — they're painted by
    // FadeDotOverlay (a full-window pass-through layer) so the whole fade sticks out OVER the
    // track-controls column instead of being clipped by this lane's viewport.

    // Draw recording clip with pulsing effect
    if (recording && recordingClip && !recordingClip->data.empty()) {
        auto elapsed = std::chrono::duration<float>(std::chrono::steady_clock::now() - recordingStartTime).count();
        float pulse = 0.85f + 0.15f * std::sin(elapsed * 4.0f);
        drawClip(g, *recordingClip, -1, pulse); // -1 = recording clip, no hover
        
        // Recording indicator glow at the end
        float endX = (recordingClip->startPosition + recordingClip->getRenderLength()) * PIXELS_PER_SAMPLE;
        g.setColour(DAWColors::recordRed.withAlpha(0.5f));
        g.fillRect(endX - 2, 0.0f, 4.0f, bounds.getHeight());
    }
    
    // Draw drag preview if this is the target track for cross-track dragging
    // Draw it here in WaveformComponent so it uses the correct coordinate system
    if (dragPreviewClip && dragPreviewPosition >= 0 && !dragPreviewClip->data.empty()) {
        // Create a temporary clip with the preview position and draw it using the same method as actual clips
        AudioClip previewClip = *dragPreviewClip;
        previewClip.startPosition = dragPreviewPosition;
        drawClip(g, previewClip, -2, 0.85f); // -2 = preview index, 85% opacity
    }
}

int WaveformComponent::getPreferredWidth() const {
    int maxWidth = 100; // Minimum
    
    if (clips) {
        for (const auto& clip : *clips) {
            int clipEnd = static_cast<int>(clip.getEndPosition() * PIXELS_PER_SAMPLE);
            maxWidth = std::max(maxWidth, clipEnd);
        }
    }
    
    // Include recording clip
    if (recording && recordingClip) {
        int recordEnd = static_cast<int>(recordingClip->getEndPosition() * PIXELS_PER_SAMPLE);
        maxWidth = std::max(maxWidth, recordEnd);
    }
    
    return maxWidth;
}

void WaveformComponent::setColor(juce::Colour c) {
    waveformColor = c;
    repaint();
}

void WaveformComponent::updateAccentColor(juce::Colour color) {
    currentAccentColor = color;
    repaint();
}

void WaveformComponent::setRecording(bool isRecording) {
    recording = isRecording;
    if (recording) {
        recordingStartTime = std::chrono::steady_clock::now();
    }
    repaint();
}
