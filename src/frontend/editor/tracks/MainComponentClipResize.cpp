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

void MainComponent::onClipResize(size_t trackIndex, int clipIndex, int newStartPosition, int newLength, bool isResizing, bool isRightEdge) {
    
    // Safety checks
    if (trackIndex >= tracks.size()) return;
    if (clipIndex < 0 || clipIndex >= static_cast<int>(tracks[trackIndex].clips.size())) return;
    
    // CRITICAL: Enforce minimum clip size in pixels (not just samples)
    // Minimum 20 pixels ensures clips are always interactable and can be expanded back
    const float PIXELS_PER_SAMPLE = 120.0f / 44100.0f;
    const int MIN_CLIP_PIXELS = 20;
    const int MIN_CLIP_SAMPLES = static_cast<int>(std::ceil(MIN_CLIP_PIXELS / PIXELS_PER_SAMPLE));
    
    if (newLength < MIN_CLIP_SAMPLES) {
        // If clip is too small, enforce minimum but preserve original state for expansion
        // Only enforce minimum if we're not already at minimum (to prevent infinite loops)
        if (newLength < MIN_CLIP_SAMPLES) {
            newLength = MIN_CLIP_SAMPLES;
        }
    }
    
    if (newStartPosition < 0) newStartPosition = 0;

    auto& clip = tracks[trackIndex].clips[clipIndex];

    // CRITICAL: Static variables must be declared at FUNCTION scope (not inside if block)
    // This ensures both if and else blocks access the SAME variables
    static size_t lastResizeTrack = SIZE_MAX;
    static int lastResizeClip = -1;
    static uint64_t lastResizeClipId = 0;    // stable id of the clip being resized this gesture
    static bool undoStateSavedForResize = false;
    static bool lastResizeWasRightEdge = false;
    static std::vector<float> baselineData;  // Current state when resize started (for operations)
    static int baselineStart = 0;            // Current start position when resize started (timeline)
    static int baselineLength = 0;           // Current data length when resize started
    static std::vector<float> maxExtendableData;  // Maximum extendable data (originalData if available)
    static int maxExtendableLength = 0;      // Maximum extendable length (originalLength if available)
    static int baselineDataOffset = 0;       // Which sample in originalData does baselineData start from (DATA position, not timeline)
    // Snapshot of the clip's effected (wet) buffers at resize start, so we can
    // re-slice them in lockstep with clip.data each drag tick — keeping the
    // effected waveform aligned with no dry flash / no Python re-render for trims.
    static std::vector<float> baselineFxL, baselineFxR, baselineFxD;
    static bool baselineFxValid = false;
    // Original-audio index the baseline wet starts at. The window snapshot starts at the
    // clip's current offset; the FULL-TAKE cache (fxSrc) starts at 0 and covers the whole
    // take, so ANY extend window is covered with no dry-fill and no re-render.
    static int baselineWetLo = 0;

    if (isResizing) {
        // COMPLETELY REWRITTEN: Simple, clean resize logic
        // Key principle: Store the FULL original data and original start position
        // Never track end positions in timeline space - always calculate from start + length

        // SIMPLE, CLEAN LOGIC:
        // 1. Detect if this is a new resize (different clip, edge changed, or clip was moved)
        // 2. If new resize: save current state as baseline (full data + start position)
        // 3. Always work from the baseline data (never from trimmed data)
        // 4. For LEFT edge: newStart = mouse position, end = baselineStart + baselineLength (fixed)
        // 5. For RIGHT edge: start stays same, end = mouse position
        
        // Capture current state BEFORE any modifications
        int currentStart = clip.startPosition;
        std::vector<float> currentData = clip.data;
        int currentLength = static_cast<int>(clip.data.size());
        
        // Detect if this is a new resize operation.
        // The baseline must stay locked for the duration of a single drag; otherwise
        // each mouse-move re-baselines from the already-trimmed clip and the opposite
        // edge appears to "move around" while resizing.
        bool isNewResize = (lastResizeTrack != trackIndex
                            || lastResizeClip != clipIndex
                            || baselineData.empty()
                            || lastResizeWasRightEdge != isRightEdge
                            || baselineLength < 1
                            || baselineStart < 0);

        // Belt-and-suspenders: if some other edit reordered the clips vector mid-gesture, the
        // re-sent positional index can point at a DIFFERENT clip than the one we started on.
        // Never operate on the wrong clip — skip this tick. (Collisions are now resolved only
        // on release, so the vector no longer changes during a drag and this won't trigger in
        // normal use; it just makes a stale index structurally harmless going forward.)
        if (!isNewResize && clip.clipId != lastResizeClipId)
            return;

        // If new resize, save current state as baseline
        // CRITICAL: iMovie-like behavior - baseline is the CURRENT state when resize starts
        // We track maximum extendable length separately for extension limits
        if (isNewResize) {
            if (!undoStateSavedForResize) {
            saveUndoState("Resize clip");
            undoStateSavedForResize = true;
            }
            lastResizeTrack = trackIndex;
            lastResizeClip = clipIndex;
            lastResizeClipId = clip.clipId;
            lastResizeWasRightEdge = isRightEdge;

            baselineData = currentData;
            baselineStart = currentStart;
            baselineLength = currentLength;

            // Snapshot the wet to slice against every resized view. PREFER the FULL-TAKE
            // cache (fxSrc): it covers the whole take starting at index 0, so extending the
            // clip back out reveals the already-effected audio with NO dry-fill and NO
            // re-render. Fall back to the current window wet (covers only [dataSrcOffset,
            // +len)) when there's no full-take cache (stretched / not yet rendered) — then
            // an extend past the window dry-fills + re-renders on release, as before.
            const std::vector<float>& fullForResize = clipExtendableSource(clip, trackIndex);
            if (clip.isSpeedNormal() && !clip.normalizeRequested && clip.fxSrcValidFor(fullForResize)) {
                baselineFxValid = true;
                baselineFxL = clip.fxSrcLeft;
                baselineFxR = clip.fxSrcRight;
                baselineFxD = clip.fxSrcDisplay;
                baselineWetLo = 0;                 // full take starts at original-audio index 0
            } else if (clip.fxCurrent()) {
                baselineFxValid = true;
                baselineFxL = clip.fxLeft;
                baselineFxR = clip.fxRight;
                baselineFxD = clip.fxDisplay;
                baselineWetLo = clip.dataSrcOffset; // window wet starts at the clip's offset
            } else {
                baselineFxValid = false;
                baselineFxL.clear(); baselineFxR.clear(); baselineFxD.clear();
                baselineWetLo = 0;
            }
            
            // Maximum extendable state (for extension limits only)
            // If clip has originalData, we can extend back to that
            // Otherwise, we can only extend to current state
            if (clip.hasOriginalState()) {
                // If the clip is currently displaying its converted instrument audio (or
                // autotuned voice), extend from instrumentData (same length, sample-aligned
                // with originalData) instead of originalData. Otherwise extending past
                // baseline would silently overwrite the converted samples with raw voice.
                const bool useConvertedSource = clipConvertedAudioActiveForTrack(clip, trackIndex);
                const std::vector<float>& extensionSource =
                    useConvertedSource ? clip.instrumentData : clip.originalData;

                maxExtendableData = extensionSource;
                maxExtendableLength = static_cast<int>(extensionSource.size());

                // The clip already knows where its window sits in the original recording —
                // trust the stored offset rather than re-deriving it by content matching.
                // Content matching misfired on silence/repeated passages (tolerance 0.001),
                // landing on the wrong offset and making the volume envelope drift relative
                // to the (unchanged) waveform on every trim/expand. dataSrcOffset is the same
                // field the envelope draw + playback are keyed to, so using it directly keeps
                // the envelope glued to the audio. Clamp in case of a stale/legacy value.
                baselineDataOffset = std::clamp(clip.dataSrcOffset, 0,
                                                std::max(0, maxExtendableLength - currentLength));
            } else {
                maxExtendableData = currentData;
                maxExtendableLength = currentLength;
                baselineDataOffset = 0;
            }
        }
        
        // Validate baseline
        if (baselineData.empty() || baselineLength < 1) {
            // Invalid baseline - use current state
            baselineData = currentData;
            baselineStart = currentStart;
            baselineLength = currentLength;
            maxExtendableData = currentData;
            maxExtendableLength = currentLength;
            baselineDataOffset = 0;
        }

        // iMovie-like behavior:
        // - Baseline is the CURRENT state when resize starts (stays at current position)
        // - Can extend back to maximum extendable length (originalLength if available)
        // - Can shorten from baseline
        // - Clip stays at current position (baselineStart) - no jumping
        
        // Restore baseline data before each resize operation
        // This ensures we always work from the baseline state
        clip.data = baselineData;
        clip.startPosition = baselineStart;

        // Original-audio index that clip.data[0] will correspond to after this
        // resize. Used to re-slice the wet (effect) buffers in lockstep below.
        // Right edge keeps the left boundary fixed at baselineDataOffset; the
        // left-edge branches override this when they move the start.
        int clipSrcStart = baselineDataOffset;

        // Now perform the resize based on which edge
        if (isRightEdge) {
            // RIGHT EDGE RESIZE:
            // - Start position stays at baseline start (current position - no jumping)
            // - Can extend back to maxExtendableLength, can compress from baseline
            clip.startPosition = baselineStart;
            
            // Clamp newLength: minimum 1, maximum maxExtendableLength (can extend back to original)
            newLength = std::max(1, std::min(maxExtendableLength, newLength));
            
            // Use maxExtendableData if extending beyond baseline, otherwise use baselineData
            if (newLength > baselineLength && maxExtendableLength > baselineLength && clip.hasOriginalState()) {
                // Extending beyond baseline - use maxExtendableData (originalData)
                clip.data = maxExtendableData;
                
                // CRITICAL: Skip samples based on DATA position (baselineDataOffset), NOT timeline position
                // Timeline position is independent - moving a clip doesn't change which samples we show
                // We skip based on where in originalData the baselineData starts
                if (baselineDataOffset > 0 && baselineDataOffset < static_cast<int>(clip.data.size())) {
                    clip.data = std::vector<float>(clip.data.begin() + baselineDataOffset, clip.data.end());
                }
                
                // Calculate maximum available length after skipping
                int maxAvailableLength = static_cast<int>(clip.data.size());
                
                // Clamp newLength to available data after skipping
                newLength = std::min(newLength, maxAvailableLength);
                newLength = std::max(1, newLength); // Ensure at least 1 sample
            } else {
                // Shortening or at baseline - use baselineData
                clip.data = baselineData;
            }
            
            // CRITICAL: Enforce minimum clip size before resize
            // Minimum 20 pixels ensures clips are always interactable
            const float PIXELS_PER_SAMPLE = 120.0f / 44100.0f;
            const int MIN_CLIP_PIXELS = 20;
            const int MIN_CLIP_SAMPLES = static_cast<int>(std::ceil(MIN_CLIP_PIXELS / PIXELS_PER_SAMPLE));
            newLength = std::max(newLength, MIN_CLIP_SAMPLES);
            
            // Resize to newLength
            clip.data.resize(newLength);

            // SAFETY: Validate clip state after resize
            if (clip.data.empty()) {
                clip.data.push_back(0.0f); // Ensure at least 1 sample
            }
            if (clip.startPosition < 0) {
                clip.startPosition = 0; // Ensure valid position
            }
        } else {
            // LEFT EDGE RESIZE:
            // MIRROR RIGHT EDGE EXACTLY BUT INVERTED
            // RIGHT EDGE: Start position stays fixed, end position moves
            // LEFT EDGE: End position stays fixed, start position moves
            
            // CRITICAL: The end position stays FIXED at the baseline's RIGHT edge.
            // This mirrors RIGHT edge where start stays fixed at baselineStart.
            // baselineLength is in BASE samples; startPosition/fixedEnd live in RENDER
            // (timeline) samples. Convert so the fixed right edge is in the same space as
            // startPosition. At speed 1.0 these are identical, which is why pre-tempo
            // resizing already works.
            auto toRender = [&](int baseLen) {
                return clip.isSpeedNormal()
                    ? baseLen
                    : std::max(1, static_cast<int>(std::lround(baseLen / (double)clip.playbackSpeed)));
            };
            int fixedEndPosition = baselineStart + toRender(baselineLength);  // timeline

            // Calculate maximum allowed length based on position in original data
            // When left edge is extended, we can only extend as far as baselineDataOffset allows
            // (can't go before position 0 in original)
            // The total available = baselineDataOffset (room to extend left) + baselineLength (current length)
            int maxAllowedLength = baselineDataOffset + baselineLength;

            // Clamp newLength: minimum 1, maximum maxAllowedLength
            newLength = std::max(1, std::min(maxAllowedLength, newLength));

            // Use maxExtendableData if extending beyond baseline, otherwise use baselineData
            if (newLength > baselineLength && maxExtendableLength > baselineLength && clip.hasOriginalState()) {
                // Extending beyond baseline - use maxExtendableData (originalData)
                clip.data = maxExtendableData;

                // For LEFT edge extension, calculate which samples to take
                // The baselineData starts at position baselineDataOffset in maxExtendableData
                // When extending left, we reveal more data from BEFORE the current start position
                // New start in originalData = baselineDataOffset - extendAmount (clamped to 0)
                int extendAmount = newLength - baselineLength;
                int targetStartInOriginal = std::max(0, baselineDataOffset - extendAmount);

                // Calculate where the data should end (baselineDataOffset + baselineLength)
                // This keeps the right boundary fixed at its current position in the original data
                int targetEndInOriginal = baselineDataOffset + baselineLength;
                targetEndInOriginal = std::min(targetEndInOriginal, static_cast<int>(clip.data.size()));

                // Take data from targetStartInOriginal to targetEndInOriginal
                if (targetStartInOriginal < static_cast<int>(clip.data.size()) && targetStartInOriginal < targetEndInOriginal) {
                    clip.data = std::vector<float>(clip.data.begin() + targetStartInOriginal, clip.data.begin() + targetEndInOriginal);
                }
                clipSrcStart = targetStartInOriginal;  // left-edge extend: new window starts here in original audio

                // Calculate maximum available length after taking the slice
                int maxAvailableLength = static_cast<int>(clip.data.size());

                // Clamp newLength to available data
                newLength = std::min(newLength, maxAvailableLength);
                newLength = std::max(1, newLength); // Ensure at least 1 sample
            } else {
                // Shortening or at baseline - use baselineData
                // MIRROR RIGHT EDGE: RIGHT edge uses baselineData directly (line 3256)
                clip.data = baselineData;
                
                // CRITICAL: For LEFT edge shortening, we need to cut off the BEGINNING (left side)
                // RIGHT edge: Uses baselineData and resizes to newLength, which cuts off the END (right side)
                // LEFT edge: We need to cut off the BEGINNING (left side) by skipping samples from the start
                // 
                // New start position = fixedEndPosition - newLength
                // Samples to skip = (fixedEndPosition - newLength) - baselineStart
                // = (baselineStart + baselineLength - newLength) - baselineStart
                // = baselineLength - newLength
                int samplesToSkip = baselineLength - newLength;
                samplesToSkip = std::max(0, std::min(baselineLength - 1, samplesToSkip));

                // Skip samples from the beginning to cut off the left edge
                if (samplesToSkip > 0 && samplesToSkip < static_cast<int>(clip.data.size())) {
                    clip.data = std::vector<float>(clip.data.begin() + samplesToSkip, clip.data.end());
                }
                clipSrcStart = baselineDataOffset + samplesToSkip;  // left-edge trim: window shifts right in original audio
            }
            
            // CRITICAL: Enforce minimum clip size before resize
            // MIRROR RIGHT EDGE: Same minimum size enforcement (line 3259-3264)
            const float PIXELS_PER_SAMPLE = 120.0f / 44100.0f;
            const int MIN_CLIP_PIXELS = 20;
            const int MIN_CLIP_SAMPLES = static_cast<int>(std::ceil(MIN_CLIP_PIXELS / PIXELS_PER_SAMPLE));
            newLength = std::max(newLength, MIN_CLIP_SAMPLES);
            
            // Resize to newLength
            // MIRROR RIGHT EDGE: Same resize operation (line 3267)
            clip.data.resize(newLength);

            // SAFETY: Validate clip state after resize
            if (clip.data.empty()) {
                clip.data.push_back(0.0f); // Ensure at least 1 sample
            }

            // CRITICAL: Calculate start position from fixed end and new RENDER length.
            // RIGHT edge: Start stays fixed at baselineStart.
            // LEFT edge: Start = fixedEnd - renderLength (inverse of right edge).
            // clip.data was just resized to newLength (base), so clip.getRenderLength()
            // is exactly round(newLength / playbackSpeed) — the same value drawClip uses,
            // so the visible right edge lands at fixedEndPosition for any tempo.
            clip.startPosition = fixedEndPosition - clip.getRenderLength();  // render space
            clip.startPosition = std::max(0, clip.startPosition); // Don't go negative
        }

        // clip.data is now the window [clipSrcStart, clipSrcStart + data.size()) within
        // originalData. Record it explicitly so save/restore never has to re-derive the
        // offset from drifting timeline positions. Without originalData there is nothing to
        // offset into, so the window is self-contained at 0.
        clip.dataSrcOffset = clip.hasOriginalState() ? clipSrcStart : 0;

        // Fades re-anchor to the moving edge like an ordinary edge fade: the stored lengths are kept
        // intact and clamped to the visible window at render time (effFadeIn/effFadeOut), so trimming
        // shows less of the fade and extending restores it. The explicit edge/top gains stay put —
        // there is no rigid offset to track anymore (the legacy rigid model is retired).

        // ---- Re-slice the wet (effect) buffers in lockstep with clip.data ----
        // clip.data is now the original-audio window [clipSrcStart, clipSrcStart+n).
        // The snapshotted wet covers [baselineWetLo, baselineWetLo+wetLen). With the
        // FULL-TAKE cache that's the WHOLE take ([0, takeLen)), so any extend window is
        // fully covered → effects shown continuously and fxRenderedKey stays current (the
        // release re-render no-ops). With only the window snapshot it covers just the old
        // window, so an extend past it dry-fills the new audio and re-renders on release.
        if (baselineFxValid && clip.hasActiveEffects() && !clip.data.empty()) {
            const int n = static_cast<int>(clip.data.size());
            const int wetLen = static_cast<int>(baselineFxL.size());  // audio baseline length
            const int wetLo = baselineWetLo;
            const int wetHi = baselineWetLo + wetLen;
            // Output range [covStart, covEnd) whose original positions fall in the wet window.
            int covStart = std::max(0, wetLo - clipSrcStart);
            int covEnd   = std::min(n, wetHi - clipSrcStart);
            if (covStart > covEnd) covStart = covEnd;  // no overlap
            const bool fullyWet = (covStart == 0 && covEnd == n);
            const bool haveDisp = (baselineFxD.size() == baselineFxL.size());

            clip.fxLeft.resize(n);
            clip.fxRight.resize(n);
            clip.fxDisplay.resize(n);
            // Dry-fill the uncovered head/tail (newly-revealed audio).
            for (int j = 0; j < covStart; ++j) { clip.fxLeft[j] = clip.fxRight[j] = clip.fxDisplay[j] = clip.data[j]; }
            for (int j = covEnd; j < n; ++j)   { clip.fxLeft[j] = clip.fxRight[j] = clip.fxDisplay[j] = clip.data[j]; }
            // Copy the wet for the covered span.
            if (covEnd > covStart) {
                const int srcOff = (clipSrcStart + covStart) - wetLo;  // index into baseline wet
                const int len = covEnd - covStart;
                std::copy(baselineFxL.begin() + srcOff, baselineFxL.begin() + srcOff + len, clip.fxLeft.begin() + covStart);
                std::copy(baselineFxR.begin() + srcOff, baselineFxR.begin() + srcOff + len, clip.fxRight.begin() + covStart);
                if (haveDisp)
                    std::copy(baselineFxD.begin() + srcOff, baselineFxD.begin() + srcOff + len, clip.fxDisplay.begin() + covStart);
                else
                    for (int j = covStart; j < covEnd; ++j) clip.fxDisplay[j] = clip.data[j];
            }
            // Current iff fully covered → playback uses the sliced wet and the
            // resize-end render is skipped; otherwise leave stale so it re-renders.
            clip.fxRenderedKey = fullyWet ? clip.fxKey() : 0;
        } else if (!baselineFxValid) {
            clip.clearFx();
        }

        // NOTE: collisions with neighbors are resolved ONCE on release (see the resize-end
        // branch below), NOT during the live drag. Carving the clips vector mid-drag used to
        // invalidate the resized clip's positional index: erasing a fully-covered neighbor at
        // a lower index shifted everything down, so the next mouse-move tick (which re-sends
        // the now-stale resizingClipIndex) operated on — and deleted — an unrelated neighbor.
        // Leaving neighbors untouched during the drag means a transient visual overlap until
        // release, exactly like dragging/moving a clip already behaves.

        // Repaint to show resize
        repaint();
        if (trackIndex < trackLanes.size() && trackLanes[trackIndex]) {
            trackLanes[trackIndex]->repaint();
        }
    } else {
        // Resize ended - finalize and rebuild player
        // CRITICAL: After resize ends, the clip's state is finalized
        // The clip is now in its new state (compressed/expanded) at its current position
        // When the user moves it and then resizes again, that NEW state becomes the baseline

        // CRITICAL: Clear ALL static state so next resize starts fresh
        undoStateSavedForResize = false;
        lastResizeTrack = SIZE_MAX;
        lastResizeClip = -1;
        lastResizeWasRightEdge = false;
        baselineData.clear();
        baselineStart = 0;
        baselineLength = 0;
        maxExtendableData.clear();
        maxExtendableLength = 0;
        baselineDataOffset = 0;
        baselineFxL.clear();
        baselineFxR.clear();
        baselineFxD.clear();
        baselineFxValid = false;
        baselineWetLo = 0;

        // Ensure clip is valid
        if (clip.data.empty()) {
            clip.data.push_back(0.0f); // At least 1 sample
        }

        // Resolve overlaps ONCE, on release — exactly like a clip MOVE does at drag-end
        // (see onClipDrag). The resized clip is temporarily lifted out, the shared, index-safe
        // handleClipCollisions trims/splits any neighbors it overlaps (removing one only when
        // the resized clip FULLY covers it), then the resized clip is re-inserted and the
        // track re-sorted. A neighbor the resized clip does not overlap is never touched.
        // `clip`/`clipIndex` are stale after this mutation — re-find the clip by id below.
        uint64_t resizedId = clip.clipId;
        if (clipIndex >= 0 && clipIndex < static_cast<int>(tracks[trackIndex].clips.size())) {
            AudioClip resized = tracks[trackIndex].clips[clipIndex];
            tracks[trackIndex].clips.erase(tracks[trackIndex].clips.begin() + clipIndex);
            handleClipCollisions(trackIndex, resized);
            tracks[trackIndex].clips.push_back(resized);
            std::sort(tracks[trackIndex].clips.begin(), tracks[trackIndex].clips.end(),
                      [](const AudioClip& a, const AudioClip& b) {
                          return a.startPosition < b.startPosition;
                      });
        }

        // Rebuild player tracks
        if (playing || recording) {
            refreshPlayerTracksAfterEdit({trackIndex});
        } else {
            player.clearTracks();
            for (const auto& track : tracks) {
                auto rendered = track.renderToBuffer();
                if (!rendered.empty()) {
                    player.addTrack(rendered, track.volume, track.muted);
                }
            }
        }

        // Resizing rebuilt clip.data (new length/content) for the resized clip AND may have
        // carved neighbors into it, so any of their wet renders can be stale. Re-validate
        // EVERY clip on the track: no-op when the wet already matches (the resized clip and
        // normal-speed carved neighbors are kept current via the full-take windowing), and a
        // re-render for any neighbor that had to fall back to dry (stretched / mid-render).
        for (int ci = 0; ci < static_cast<int>(tracks[trackIndex].clips.size()); ++ci)
            requestClipEffectRender(trackIndex, ci);

        // If the resized clip is on an instrument track (or keyed Voice) but its converted
        // full-take cache can't cover the new window — e.g. a cut fragment whose
        // instrumentData wasn't restored on reload — re-render the instrument so EXPANDING a
        // cut clip never drops back to the raw base voice. onJobComplete re-applies the
        // per-note edits AND the octave shift, and resourceDataKeepingTrim keeps the new
        // (expanded) window. A properly converted clip (cache present) returns false from
        // clipNeedsConversion, so it stays instant (windows from instrumentData, no re-render).
        // The resized clip's index shifted when overlaps were resolved above — re-find it by
        // its stable id before re-rendering its instrument audio.
        for (int ci = 0; ci < static_cast<int>(tracks[trackIndex].clips.size()); ++ci) {
            auto& rc = tracks[trackIndex].clips[ci];
            if (rc.clipId != resizedId) continue;
            if (!rc.isFxClip && rc.hasOriginalState() && clipNeedsConversion(trackIndex, rc))
                processClipForInstrument(trackIndex, static_cast<size_t>(ci));
            break;
        }

        // Update container size
        updateTrackContainerSize();
        
        // Repaint all tracks
        repaint();
        for (size_t i = 0; i < trackLanes.size(); i++) {
            if (i < trackLanes.size() && trackLanes[i]) {
                trackLanes[i]->repaint();
            }
        }
    }
}
