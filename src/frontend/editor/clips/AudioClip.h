#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include <juce_gui_extra/juce_gui_extra.h>
#include <juce_graphics/juce_graphics.h>
#include <juce_core/juce_core.h>
#include <juce_events/juce_events.h>
#include <juce_audio_devices/juce_audio_devices.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include "audio/AudioRecorder.hpp"
#include "audio/AudioPlayer.hpp"
#include "project/Project.h"
#include "fx/EffectSystem.h"
#include "editor/effects/FLStudioEffectsDialog.h"
#include "voice/VoiceToInstrument.h"
#include "fx/EffectRenderProcessor.h"
#include "fx/LiveFxPreviewProcessor.h"
#include "voice/TrackConversionOverlay.h"
#include "common/TitleLogo.h"
#include <vector>
#include <string>
#include <chrono>
#include <functional>
#include <memory>
#include <map>
#include <set>
#include <unordered_map>
#include <unordered_set>
#include <optional>
#include <atomic>
#include <cstdint>
#include <thread>

// Stable, monotonically-increasing clip identity. 0 = unassigned.
// Conversion jobs reference clips by id (not by index) so that moves, sorts,
// splits, and erases between queue-time and completion don't write results to
// the wrong clip.
inline uint64_t makeClipId() {
    static std::atomic<uint64_t> counter{0};
    return ++counter;
}

// Individual audio clip within a track
struct AudioClip {
    uint64_t clipId = 0;    // Stable identity - assign via makeClipId() at every creation site
    // PERSISTED id naming this clip's binary audio sidecar files (audio/<id>.f32,
    // .orig.f32, .inst.f32). Empty = not yet written / migrated from an old
    // base64 project; assigned (and de-duplicated) on save by ensureClipAudioIds.
    // Cleared at clip-copy sites so a copy never shares another clip's files.
    std::string audioFileId;
    int startPosition = 0;  // Start position in samples
    std::vector<float> data;
    juce::Colour color = juce::Colour(0xff4a90d9);

    // Original state - stored when clip is first created (for expansion back to original)
    std::vector<float> originalData;  // Full original audio data (never modified)
    int originalStartPosition = 0;    // Original start position when first created

    // Offset (in base samples) of data[0] within originalData. 0 = window starts at the
    // original start. This is the source of truth for trim persistence — independent of
    // timeline position and playbackSpeed, so moving/stretching a trimmed clip can't drift
    // it. Maintained at the trim/split sites (onClipResize, onSplitAtPlayhead,
    // makeClipFragment); default 0 is correct for any clip whose data == originalData.
    int dataSrcOffset = 0;

    // Voice-to-instrument processing
    std::vector<float> instrumentData;  // Pipeline output (empty = not processed)
    std::string convertedInstrument;    // Instrument name instrumentData was produced for ("" = none)
    enum class InstrumentProcessingState { None, Queued, Processing, Done, Error };
    InstrumentProcessingState instrumentProcessingState = InstrumentProcessingState::None;

    // Per-clip key (auto-tune target for THIS clip's conversion). The key change
    // re-runs the conversion on originalData, snapping notes to the chosen scale
    // (same engine as the global project key). clipKeyRoot: -2 = inherit project
    // key, -1 = explicit None (no snapping), 0..11 = C..B. convertedKeyRoot/Scale
    // record what the current instrumentData was actually built with, so we only
    // re-convert when the user explicitly changes the clip's key.
    int clipKeyRoot = -2;
    juce::String clipScale = "major";
    int convertedKeyRoot = -2;
    juce::String convertedScale = "major";

    // FX clips (risers/impacts/sweeps from the FX clip browser) are pitched/atonal
    // samples with no musical key, so the effects-panel "Key" control TRANSPOSES
    // them (via a single PitchShiftEffect) instead of running the autotune-to-scale
    // conversion that only makes sense for a recorded voice. isFxClip also exempts
    // the clip from voice-to-instrument conversion so its audio is never corrupted.
    // fxBaseKeyRoot is the pitch-class the clip is treated as sounding in (the
    // project key at add time, or 0 = C if the project key is None); the Key
    // dropdown transposes by (targetRoot - fxBaseKeyRoot) semitones relative to it.
    bool isFxClip = false;
    int fxBaseKeyRoot = 0;
    // Short category tag shown in the clip's top-right identity badge for FX clips
    // (e.g. "Riser", "Impact", "Sweep") in place of the track's instrument name, so
    // an FX clip reads as an FX, not an instrument. Empty -> badge shows "FX".
    std::string fxLabel;

    // Transient fields used by loadProjectMetadataOnly: hold base64 strings
    // before decodeClipAudio expands them into data / instrumentData. Cleared
    // after decode; empty during all normal runtime operation.
    juce::String pendingAudioBase64;
    int pendingSampleCount = 0;
    juce::String pendingInstrumentBase64;
    int pendingInstrumentSampleCount = 0;
    juce::String pendingConvertedInstrument;  // captured here so decoder can apply name
    int pendingVisibleOffset = 0;             // LEGACY (old saves): offset into full originalData
    int pendingVisibleLength = 0;             // LEGACY (old saves): length of visible slice; 0 = no trim
    // Current format: audioData holds the VISIBLE (chopped) audio restored verbatim; the full
    // original is stored separately only when the clip is trimmed, so a chopped clip can never
    // re-expand on reload while drag-out un-trim still works.
    juce::String pendingOriginalAudioBase64;  // full original audio (present only when trimmed)
    int pendingOriginalSampleCount = 0;
    int pendingDataSrcOffset = 0;             // window offset of data[0] within originalData

    // New binary-sidecar format: loadProjectMetadataOnly stashes the raw .f32
    // file paths here (instead of base64) and decodeClipAudio reads them into
    // data / originalData / instrumentData. Invalid/empty = use the base64
    // fields above (old project) or nothing.
    juce::File pendingAudioFile;
    juce::File pendingOriginalFile;
    juce::File pendingInstrumentFile;
    // Persisted wet effect render (so the clip loads fully-effected with no
    // re-render). decodeClipAudio reads these into fxLeft/fxRight + fxRenderedKey.
    juce::File pendingFxLeftFile;
    juce::File pendingFxRightFile;
    int pendingFxSampleCount = 0;
    uint64_t pendingFxRenderedKey = 0;
    // Persisted FULL-TAKE wet cache (trimmed clips only; see fxSrcLeft/fxSrcRight).
    // decodeClipAudio reads these into fxSrc* so the post-load full-take render —
    // which used to visibly snap the waveform right after reveal — never fires.
    juce::File pendingFxSrcLeftFile;
    juce::File pendingFxSrcRightFile;
    int pendingFxSrcSampleCount = 0;
    uint64_t pendingFxSrcKey = 0;
    // Persisted time-stretch buffer (stretched clips only; see speedData). Restoring
    // it (with its speedIsHQ key state) lets a stretched clip's persisted wet
    // re-validate on load, so nothing re-renders/reshapes after reveal.
    juce::File pendingSpeedFile;
    int pendingSpeedSampleCount = 0;
    bool pendingSpeedIsHQ = false;

    // ===== Volume envelope (crescendo / decrescendo) =====
    // A user-drawn loudness curve over the clip: a list of breakpoints (time -> gain)
    // that is multiplied into the playback gain alongside clipVolume. Fully
    // non-destructive (no audio is rewritten) and re-editable. Offsets are in BASE samples
    // in the ORIGINAL-audio domain (relative to originalData[0], i.e. the dataSrcOffset
    // domain), so the envelope stays glued to the audio when the clip is trimmed/expanded;
    // independent of playbackSpeed. Gain is LINEAR (0.0 .. ENVELOPE_MAX_GAIN), matching clipVolume.
    static constexpr float ENVELOPE_MAX_GAIN = 2.0f;  // display + applied ceiling (0..200%)
    struct EnvelopePoint { int sampleOffset; float gain; };
    std::vector<EnvelopePoint> volumeEnvelope;  // kept sorted ascending by sampleOffset
    bool volumeEnvelopeEnabled = false;         // true once the envelope shapes playback
    // NOTE: the inline editor's "which clip is being edited" state is transient UI and
    // lives on WaveformComponent (envelopeEditClipIndex), not on the clip — never serialized.

    // ===== Fade in / out (base-domain anchored, like volumeEnvelope) =====
    // A fade is an equal-power gain curve over an ABSOLUTE base-audio range (originalData /
    // dataSrcOffset domain) — exactly like the volume envelope's sampleOffsets and the per-note
    // editor. Because the curve is anchored to the AUDIO (not the visible window edges), a CUT or a
    // TRIM just re-windows the SAME curve through dataSrcOffset: both halves of a cut read identical
    // gains at every base sample, so the waveform taper never shifts (no per-fragment
    // renormalization — that was the old bug). fade-in rises from gain 0 at fadeInStartBase to
    // fadeInTopGain at fadeInEndBase; fade-out falls from fadeOutTopGain at fadeOutStartBase to 0 at
    // fadeOutEndBase. A fade EXISTS iff end > start. The gain multiplies into playback/display gain
    // alongside the volume envelope & clipVolume — non-destructive, composes with effects/tempo/
    // normalize. Persisted. The "which clip is fade-edited" state is transient UI on
    // WaveformComponent (fadeEditClipIndex), not on the clip — never serialized.
    int   fadeInStartBase  = 0;   // outer (silent) edge of the fade-in
    int   fadeInEndBase    = 0;   // completion (top dot) of the fade-in
    int   fadeOutStartBase = 0;   // completion (top dot) of the fade-out
    int   fadeOutEndBase   = 0;   // outer (silent) edge of the fade-out
    // Completion (top) gain — the gain the fade reaches at its inner (top) dot, draggable in Y. Persisted.
    float fadeInTopGain   = 1.0f;
    float fadeOutTopGain  = 1.0f;
    // Curve shape = a 2D MID control point the curve passes through (the draggable middle dot, free in X
    // AND Y, kept left of + below the top dot). The fade is the PARABOLA through (startBase,0),
    // (midBase,midGain), (endBase,topGain) [fade-in; mirror for fade-out]. midBase is an absolute base
    // offset (glues on cut/trim like the other anchors); midGain is its absolute gain. Persisted.
    int   fadeInMidBase   = 0;    float fadeInMidGain  = 0.0f;
    int   fadeOutMidBase  = 0;    float fadeOutMidGain = 0.0f;
    // LEGACY curve exponent (load/migration ONLY — superseded by the mid control point above). On load,
    // if the mid keys are absent, the mid point is derived from this so old fades keep their look.
    float fadeInCurve  = 1.0f;
    float fadeOutCurve = 1.0f;
    // Transient (NOT persisted): false right after loading an OLD project whose fades were stored as
    // visible edge lengths — the base anchors are rebuilt from the legacy fields once data +
    // dataSrcOffset are materialized (rebuildFadeAnchorsFromLegacy). Always true for new/edited clips.
    bool  fadeAnchorsLoaded = true;
    // ===== LEGACY fade fields (load + old-reader interop ONLY) =====
    // Old projects stored fades as visible edge lengths (fadeInSamples/fadeOutSamples) plus a retired
    // "rigid" cut model (offset + flag). These are read on load to rebuild the base anchors above, and
    // fadeInSamples/fadeOutSamples are still WRITTEN (derived spans) so an older build can still show
    // the fade. Nothing in the live model reads them.
    int  fadeInSamples  = 0;
    int  fadeOutSamples = 0;
    int  fadeInOffset   = 0;
    int  fadeOutOffset  = 0;
    bool fadeInRigid    = false;
    bool fadeOutRigid   = false;

    // ===== Per-note pitch editor ("Edit Notes" mode) =====
    // The detected notes for this clip, from the voice-to-instrument pipeline. The
    // editor visualizes these (piano-roll style, inline like the volume envelope)
    // and lets the user drag a note to a new chromatic pitch; on release the clip
    // re-renders from this list (instrument: rebuild MIDI; voice: per-note pitch
    // shift). Offsets are BASE samples (originalData / dataSrcOffset domain), like
    // the volume envelope, so notes stay glued through trim/extend/stretch.
    // midiPitch is what renders; detectedPitch is what the detector produced, so an
    // edit can survive a later re-detection / whole-clip key change by onset match.
    // All times use NOTE_SAMPLE_RATE. Persisted with the project.
    static constexpr int NOTE_SAMPLE_RATE = 44100;  // base rate for note offset<->seconds
    struct DetectedNote {
        int  startOffset = 0;     // base-domain sample offset
        int  endOffset = 0;       // base-domain sample offset
        int  midiPitch = 60;      // authoritative pitch used to render / shown (0-127)
        int  velocity = 90;       // 1-127
        int  detectedPitch = 60;  // baseline rendered pitch; edited == (midiPitch != detectedPitch)
        int  rawPitch = 60;       // raw sung pitch (pre key-snap) — the VOICE shift base
        bool edited = false;      // user overrode midiPitch
    };
    std::vector<DetectedNote> detectedNotes;  // sorted ascending by startOffset
    // Global per-clip transpose applied ON TOP of each note's midiPitch at window/label/render
    // time only — never mutates midiPitch/detectedPitch, so per-note edits, creep-prevention,
    // and key-change survival keep working unchanged. Split into a coarse octave step and a
    // fine semitone step (two side-by-side note-editor menus); they compose additively.
    // Both persisted ("nos" / "nss").
    int noteOctaveShift = 0;     // octaves (×12 semitones)
    int noteSemitoneShift = 0;   // semitones (±1 per step)
    // Combined transpose in semitones — the single value every effective-pitch site uses so
    // the octave and semitone shifts always compose.
    int totalNoteShiftSemis() const { return noteOctaveShift * 12 + noteSemitoneShift; }
    bool hasDetectedNotes() const { return !detectedNotes.empty(); }
    bool hasEditedNotes() const {
        for (const auto& n : detectedNotes) if (n.edited) return true;
        return false;
    }
    // True when the clip carries any note-editor override that a notes-render must reproduce
    // (a per-note pitch edit OR a global octave/semitone shift) — used by move/paste-onto-Voice
    // so the edits/shift survive adopting the destination instrument.
    bool hasNoteOverrides() const { return totalNoteShiftSemis() != 0 || hasEditedNotes(); }
    // Transient UI state ("which clip is being note-edited") lives on
    // WaveformComponent (noteEditClipIndex), not here — never serialized.

    // Effect routing and clip volume (FL Studio style)
    int mixerTrackIndex = -1;  // -1 = use parent track, >=0 = route to specific mixer track
    float clipVolume = 1.0f;   // Pre-effect volume (0.0 to 1.0+)

    // Clip effects
    std::vector<std::shared_ptr<AudioEffect>> effects;
    std::string name = "Clip";  // Clip name for display

    // ===== Per-clip playback speed (time-stretch, pitch preserved) =====
    // Top-level display/playback transform only. The translation pipeline always
    // ingests the pristine `originalData`, so speed never affects translation.
    // 1.0 = normal; >1 = faster (shorter/narrower); <1 = slower (longer/wider).
    // Derived from tempo: playbackSpeed = clipTempo / baseTempo (see applyTempoToSpeed).
    float playbackSpeed = 1.0f;
    // Per-clip tempo. baseTempo is the project BPM captured when the clip was
    // recorded/imported (the tempo at which it plays 1x). clipTempo is the current,
    // user-adjustable tempo; default equals baseTempo. Lowering clipTempo slows/widens
    // the clip, raising it speeds/narrows it. Captured base is independent of later
    // project-BPM changes (clips stay put).
    float baseTempo = 120.0f;
    float clipTempo = 120.0f;
    // Keep playbackSpeed in sync with the tempo ratio (clamped to the stretch range).
    void applyTempoToSpeed() {
        playbackSpeed = (baseTempo > 1e-3f)
            ? juce::jlimit(0.25f, 4.0f, clipTempo / baseTempo) : 1.0f;
    }
    // Derived playback buffer for the current speed. Persisted for stretched clips
    // (audio/<id>.spd.f32 + speedIsHQ in JSON) so a reload restores the exact buffer
    // the wet render was keyed on — without it a stretched clip re-renders (and
    // visibly reshapes) right after the project reveals. Two qualities:
    //  - cheap: a fast linear resample (correct duration, slightly pitch-shifted), produced
    //    on the message thread by ensureSpeedBuffer() so playback never blocks.
    //  - HQ:    the pitch-preserving Signalsmith stretch, computed on a background thread
    //    and swapped in by MainComponent::applyStretchResult() when ready.
    mutable std::vector<float> speedData;
    mutable int   speedCacheBaseLen = -1;    // data.size() speedData was built for
    mutable float speedCacheSpeed   = 0.0f;  // playbackSpeed speedData was built for
    mutable bool  speedIsHQ         = false; // true once the HQ stretch has been swapped in
    mutable uint64_t speedCacheDataFP = 0;   // fingerprint of `data` speedData was built for
    // Bumped on every tempo change; lets background HQ results detect that they're stale.
    uint64_t stretchGeneration = 0;

    // Per-clip STEREO wet audio: clip.data run through the effect chain by the
    // pedalboard subprocess (EffectRenderProcessor). Frame-aligned to data.size().
    // When empty or stale, renderToBuffer() plays the dry signal (mono → centre).
    // Never serialized — re-rendered on demand in the background.
    mutable std::vector<float> fxLeft, fxRight;
    mutable uint64_t fxRenderedKey = 0;   // fxKey() the wet buffer was rendered for
    // Mono sum of the wet render, for the waveform DISPLAY only (playback/export
    // use the stereo fxLeft/fxRight). Same length as data; cleared with the wet.
    mutable std::vector<float> fxDisplay;

    // FULL-TAKE wet cache (base-domain). The effect chain rendered over the clip's
    // ENTIRE base source (originalData / instrumentData), not just the visible window.
    // fxLeft/fxRight/fxDisplay above are a WINDOW [dataSrcOffset, +data.size()) of
    // these. Lets trim/extend (and cut) re-window the wet with NO re-render — pulling a
    // clip back out just reveals more of the already-effected take. Maintained at NORMAL
    // speed only. Persisted for TRIMMED clips (audio/<id>.fxsl/.fxsr.f32 + fxSrcKey in
    // JSON) so a cut/trimmed clip reloads extend-ready with no full-take heal render;
    // untrimmed clips re-derive it for free from the window wet (the adopt shortcut in
    // requestClipEffectRender). fxSrcDisplay is always recomputed on load (kPreviewBudget)
    // so it stays byte-identical to what onJobComplete/live-preview produce.
    // Length == the full base source.
    mutable std::vector<float> fxSrcLeft, fxSrcRight, fxSrcDisplay;
    mutable uint64_t fxSrcKey = 0;   // fxKey(fingerprintOf(fullSource)) the cache was rendered for

    // LIVE C++ PREVIEW (transient, NEVER serialized, never written to .fxl/.fxr).
    // Produced by the in-process juce::dsp chain (LiveFxPreviewProcessor) while a
    // slider is being dragged so the clip morphs in real time. Cleared the instant
    // the HQ pedalboard wet lands (onJobComplete) or the gesture/panel/clip ends.
    // Kept DISTINCT from fxLeft/fxRight so it can never pollute the HQ cache, the
    // fxKey/fxRenderedKey bookkeeping, the onJobComplete stale guard, or disk
    // persistence. Frame-aligned to data.size().
    mutable std::vector<float> fxPreviewLeft, fxPreviewRight;
    mutable std::vector<float> fxPreviewDisplay;   // mono sum, display only
    mutable bool fxPreviewActive = false;

    // Normalize toggle (session-scoped): when a Normalize is applied we stash the
    // pre-normalize audio here so a second click can restore it (the loudness
    // limiter is non-invertible, so we can't just divide by a gain). normalizedDataFP
    // is the dataFingerprint() captured right after applying; if the clip's audio
    // later changes by other means the fingerprint stops matching and the toggle
    // self-clears (no manual invalidation). Neither field is persisted — once a
    // project is saved the normalize is committed.
    std::vector<float> preNormalizeData;
    uint64_t normalizedDataFP = 0;

    // User asked for this clip to be loudness-normalized. Unlike normalizedDataFP
    // (which self-clears when `data` changes), this PERSISTS so a key/scale change
    // that rebuilds `data` can re-bake the normalize on the new audio. Set on the
    // Normalize click, cleared on Un-Normalize. Saved with the project.
    bool normalizeRequested = false;

    // O(1) content fingerprint of `data`. The speed buffer caches a time-stretched
    // copy of `data`; because instrument conversion replaces `data` with audio of the
    // SAME length (and same speed), length+speed alone can't tell the cache that the
    // content changed — so playback would keep serving the stale stretched voice. This
    // fingerprint makes the cache notice any content swap (convert, revert-to-voice,
    // record-over, undo) and rebuild. Truncating cast keeps it dependency-free.
    // O(1) content fingerprint of an arbitrary buffer (same scheme as dataFingerprint).
    // Used to key the full-take wet cache (fxSrcKey) against the full base source.
    static uint64_t fingerprintOf(const std::vector<float>& buf) {
        uint64_t h = 1469598103934665603ULL;
        auto mix = [&h](uint64_t v){ h ^= v + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2); };
        const size_t n = buf.size();
        mix(n);
        if (n) {
            const size_t idx[6] = {0, n / 5, (2 * n) / 5, (3 * n) / 5, (4 * n) / 5, n - 1};
            for (size_t k = 0; k < 6; ++k)
                mix(static_cast<uint64_t>(static_cast<int64_t>(buf[idx[k]] * 1000000.0)));
        }
        return h;
    }
    uint64_t dataFingerprint() const { return fingerprintOf(data); }

    // True when this clip is currently normalized AND we still hold the audio to
    // revert to (i.e. a second button click can un-normalize it). Self-clears if
    // the clip's audio was changed by another edit since the normalize.
    bool canUnNormalize() const {
        return !preNormalizeData.empty() && normalizedDataFP != 0
            && normalizedDataFP == dataFingerprint();
    }

    bool isSpeedNormal() const { return std::abs(playbackSpeed - 1.0f) < 1e-4f; }
    // Build speedData (cheap linear resample) when stale. Defined in MainComponent.cpp.
    // Fast — never runs the FFT time-stretch; that's done off-thread (see applyStretchResult).
    void ensureSpeedBuffer() const;
    // Drop the cached playback buffer so it rebuilds for the new speed.
    void invalidateSpeedBuffer() const {
        speedData.clear();
        speedCacheBaseLen = -1;
        speedCacheSpeed = 0.0f;
        speedIsHQ = false;
        speedCacheDataFP = 0;
    }
    // True when speedData is a CONSISTENT stretched buffer for this clip's data+speed —
    // HQ or the cheap pre-warm resample alike (speedIsHQ says which). Same staleness rule
    // as ensureSpeedBuffer(). Split/copy paths inherit THIS state verbatim so a cut never
    // forces a quality change (the cheap->HQ upgrade re-renders the wet and visibly/audibly
    // reshapes the clip — it must only happen at its usual trigger, play-time warming).
    bool isSpeedBufferCurrent() const {
        return speedCacheBaseLen == static_cast<int>(data.size())
            && std::abs(speedCacheSpeed - playbackSpeed) < 1e-6f && !speedData.empty()
            && speedCacheDataFP == dataFingerprint();
    }
    // True when speedData is the current, HQ buffer for this clip's data+speed.
    bool isSpeedBufferHQCurrent() const { return speedIsHQ && isSpeedBufferCurrent(); }
    // Audio for PLAYBACK only (renderToBuffer). Visuals must NOT call this.
    const std::vector<float>& getPlaybackData() const {
        if (isSpeedNormal()) return data;
        ensureSpeedBuffer();
        return speedData;
    }
    // True when at least one effect would audibly change this clip right now.
    bool hasActiveEffects() const {
        for (const auto& e : effects)
            if (e && e->enabled && !e->bypass) return true;
        return false;
    }
    // Serialize the active effects (in chain order) to the JSON that the Python
    // FX renderer (cli_apply_fx.py / user_fx.py) consumes. Empty array == dry.
    // Only called when enqueuing a render, so the per-effect allocations here
    // are off the hot path. Member names mirror the user_fx.py mapping.
    juce::String effectsJson() const;
    // Cheap identity of {dry audio + active effects+params}. Hashes the synced
    // normalized parameter maps (no allocations), so it changes whenever the
    // user moves any slider. When it changes, a prior wet render is stale.
    uint64_t fxKey() const { return fxKey(dataFingerprint()); }
    // Overload that reuses an already-computed dataFingerprint() so the slider hot
    // path doesn't fingerprint the clip twice per tick (snapshot guard + key).
    uint64_t fxKey(uint64_t fp) const {
        uint64_t h = fp;
        auto mix = [&h](double v) {
            uint64_t u = static_cast<uint64_t>(static_cast<int64_t>(std::llround(v * 1000.0)));
            h ^= u + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2);
        };
        for (const auto& e : effects) {
            if (!e || !e->enabled || e->bypass) continue;
            mix(static_cast<double>(static_cast<int>(e->type)));
            for (const auto& kv : e->parameters) mix(kv.second.value);
        }
        // Effects now render against the post-stretch playback buffer (getPlaybackData),
        // so the wet depends on the tempo too: fold in the speed and whether the HQ
        // stretch has landed, so a tempo change (and the cheap->HQ swap) invalidates the
        // wet. Gated on !isSpeedNormal() so normal-speed keys stay byte-identical (saved
        // wet for un-stretched clips still matches on reload — no mass re-render).
        if (!isSpeedNormal()) {
            mix(playbackSpeed);
            mix(speedIsHQ ? 1.0 : 0.0);
        }
        return h;
    }
    // True when fxLeft/fxRight are the current wet render for this clip. Length is the
    // render (playback) length: the wet is rendered on getPlaybackData(), which is the
    // stretched buffer when the tempo isn't 1.0 (== data.size() at normal speed).
    bool fxCurrent() const {
        const size_t rl = static_cast<size_t>(getRenderLength());
        return fxRenderedKey != 0 && fxRenderedKey == fxKey()
            && fxLeft.size() == rl && fxRight.size() == rl;
    }
    void clearFx() const { fxLeft.clear(); fxRight.clear(); fxDisplay.clear(); fxRenderedKey = 0; }

    void clearFxSrc() const { fxSrcLeft.clear(); fxSrcRight.clear(); fxSrcDisplay.clear(); fxSrcKey = 0; }
    // True when the full-take wet cache matches the given full base source + the current
    // effect chain (base-domain key, so it survives trim/extend which only change the
    // window). Caller passes the source from clipExtendableSource().
    bool fxSrcValidFor(const std::vector<float>& fullSrc) const {
        return fxSrcKey != 0 && fxSrcLeft.size() == fullSrc.size()
            && fxSrcRight.size() == fullSrc.size()
            && fxSrcKey == fxKey(fingerprintOf(fullSrc));
    }
    // Re-window the visible wet (fxLeft/fxRight/fxDisplay) from the full-take cache for
    // the window [off, off+len). Sets fxRenderedKey current so fxCurrent() is true and no
    // re-render fires. Only valid at normal speed (window length == render length). Returns
    // false (and does nothing) if the cache can't cover the window.
    bool windowFxFromSrc(int off, int len) const {
        if (off < 0 || len <= 0) return false;
        if (fxSrcLeft.size() != fxSrcRight.size()) return false;
        const int srcLen = static_cast<int>(fxSrcLeft.size());
        if (srcLen == 0 || off + len > srcLen) return false;
        fxLeft.assign(fxSrcLeft.begin() + off, fxSrcLeft.begin() + off + len);
        fxRight.assign(fxSrcRight.begin() + off, fxSrcRight.begin() + off + len);
        if (static_cast<int>(fxSrcDisplay.size()) >= off + len)
            fxDisplay.assign(fxSrcDisplay.begin() + off, fxSrcDisplay.begin() + off + len);
        else
            fxDisplay.clear();
        fxRenderedKey = fxKey();
        return true;
    }
    // True when the transient live preview is populated and frame-aligned. When
    // true, renderToBuffer()/displayWaveform() prefer it over the HQ wet/dry so the
    // clip morphs as the user drags an effects slider.
    bool fxPreviewValid() const {
        const size_t rl = static_cast<size_t>(getRenderLength());
        return fxPreviewActive
            && fxPreviewLeft.size()  == rl
            && fxPreviewRight.size() == rl;
    }
    // Drop the live preview (HQ wet landed, gesture ended, clip switched, etc.).
    void clearFxPreview() const {
        fxPreviewLeft.clear(); fxPreviewRight.clear();
        fxPreviewDisplay.clear(); fxPreviewActive = false;
    }
    // Mono audio the WAVEFORM should draw: the effected (wet) shape when effects
    // are active and a render exists, else the dry instrument/voice. Tolerates a
    // one-render-stale fxDisplay during a re-render so the waveform doesn't flash
    // back to dry while the user drags a slider.
    const std::vector<float>& displayWaveform() const {
        // The wet buffers are render (playback) length (rendered on getPlaybackData);
        // at normal speed that's data.size(). The paint maps render columns -> source
        // via sp = sourceLen/totalSamples, so a render-length wet draws correctly too.
        const size_t rl = static_cast<size_t>(getRenderLength());
        // Live preview wins so the waveform reshapes the instant a slider moves.
        if (fxPreviewValid() && fxPreviewDisplay.size() == rl)
            return fxPreviewDisplay;
        if (hasActiveEffects() && !fxDisplay.empty() && fxDisplay.size() == rl)
            return fxDisplay;
        return data;
    }
    // On-screen / timeline length in samples. Computed directly from the base length and
    // speed (no time-stretch), so resizing the clip is instant. Matches the stretched
    // buffer length exactly: timeStretchPreservePitch() returns round(inLen/speed).
    int getRenderLength() const {
        if (isSpeedNormal()) return static_cast<int>(data.size());
        if (data.empty()) return 0;
        return std::max(1, static_cast<int>(std::lround(data.size() / static_cast<double>(playbackSpeed))));
    }
    // Render (on-screen / timeline) samples per base-`data` sample. A base offset b
    // maps to render offset b * renderScale(). 1.0 when speed is normal.
    float renderScale() const { return isSpeedNormal() ? 1.0f : (1.0f / playbackSpeed); }

    int getEndPosition() const { return startPosition + getRenderLength(); }
    int getLength() const { return static_cast<int>(data.size()); }
    int getOriginalEndPosition() const { return originalStartPosition + static_cast<int>(originalData.size()); }
    int getOriginalLength() const { return static_cast<int>(originalData.size()); }
    bool hasOriginalState() const { return !originalData.empty(); }

    // True when the clip's converted take (instrument render OR autotuned voice) is the
    // ACTIVE audio for a track whose instrument is `trackInstrument`. Static (track passed
    // by name) so the project-load decode thread — which has no MainComponent — and the
    // editor share ONE copy of this rule; MainComponent::clipConvertedAudioActiveForTrack
    // delegates here.
    static bool convertedAudioActive(const AudioClip& clip, const std::string& trackInstrument) {
        if (clip.instrumentData.empty() || clip.convertedInstrument.empty()) return false;
        // Exact instrument match, OR the autotune pseudo-instrument on a Voice track (whose
        // convertedInstrument is "autotune", never equal to the track name "Voice").
        const bool nameMatch = (clip.convertedInstrument == trackInstrument)
            || (clip.convertedInstrument == "autotune" && trackInstrument == "Voice");
        return nameMatch && clip.instrumentData.size() == clip.originalData.size();
    }
    // The clip's FULL base take that effects render over (and trim/extend re-window from):
    // the converted take when it's the active one for the track, otherwise the raw original
    // recording, otherwise the clip's own data (no original to extend into). `data` is
    // always a window into this.
    static const std::vector<float>& extendableSource(const AudioClip& clip,
                                                      const std::string& trackInstrument) {
        if (clip.hasOriginalState())
            return convertedAudioActive(clip, trackInstrument) ? clip.instrumentData
                                                               : clip.originalData;
        return clip.data;
    }

    // Re-source `data` from a full-length buffer (originalData or instrumentData —
    // both length-aligned with originalData) while PRESERVING the current trim
    // window [dataSrcOffset, dataSrcOffset + getLength()). Moving a clip, swapping
    // its instrument/key, or reloading a project must never change a trimmed clip's
    // visible length. If the clip isn't trimmed, copies the whole buffer. The only
    // legitimate un-trim is a drag-out resize (onClipResize), which never calls this.
    void resourceDataKeepingTrim(const std::vector<float>& full);

    // Deep copy effects so duplicated clips get independent effect instances
    void deepCopyEffects();

    // Volume-envelope gain at a base-`data` sample position. Returns 1.0 (no-op) when
    // the envelope is disabled or empty. Linear interpolation in amplitude between
    // breakpoints; flat hold before the first point and after the last; a single point
    // applies a constant gain. volumeEnvelope is assumed sorted ascending by offset.
    float getEnvelopeGainAtPosition(int baseSampleIndex) const {
        if (!volumeEnvelopeEnabled || volumeEnvelope.empty()) return 1.0f;
        // Called with a visible-`data` index; envelope offsets are in the ORIGINAL-audio
        // domain (relative to originalData[0]), so map through dataSrcOffset. This keeps the
        // envelope glued to the audio when the clip is trimmed/expanded.
        const int idx = baseSampleIndex + dataSrcOffset;
        if (volumeEnvelope.size() == 1) return volumeEnvelope[0].gain;
        if (idx <= volumeEnvelope.front().sampleOffset) return volumeEnvelope.front().gain;
        if (idx >= volumeEnvelope.back().sampleOffset)  return volumeEnvelope.back().gain;
        for (size_t i = 1; i < volumeEnvelope.size(); ++i) {
            const auto& a = volumeEnvelope[i - 1];
            const auto& b = volumeEnvelope[i];
            if (idx <= b.sampleOffset) {
                const float span = static_cast<float>(b.sampleOffset - a.sampleOffset);
                const float t = span > 0.0f
                    ? static_cast<float>(idx - a.sampleOffset) / span : 0.0f;
                return a.gain + t * (b.gain - a.gain);
            }
        }
        return volumeEnvelope.back().gain;
    }
    bool hasVolumeEnvelope() const { return volumeEnvelopeEnabled && !volumeEnvelope.empty(); }
    // True when the envelope does nothing audible (empty, or every point sits at ~100%).
    bool isEnvelopeFlatUnity() const {
        for (const auto& p : volumeEnvelope)
            if (std::abs(p.gain - 1.0f) > 0.01f) return false;
        return true;
    }

    // ===== Fade in / out gain (base-domain, mirrors getEnvelopeGainAtPosition) =====
    // A fade EXISTS iff its inner end is past its outer edge.
    bool hasFadeIn()  const { return fadeInEndBase  > fadeInStartBase; }
    bool hasFadeOut() const { return fadeOutEndBase > fadeOutStartBase; }
    bool hasFades()   const { return hasFadeIn() || hasFadeOut(); }

    // Fade-IN factor (0..1) at a visible-`data` index. The curve is anchored in the ABSOLUTE base
    // domain (like the volume envelope): the visible index maps through dataSrcOffset and the span is
    // FIXED, so a cut/trim re-windows the SAME curve without renormalizing (no taper shift on a cut).
    // Shape = the PARABOLA through (start,0), (mid,midGain), (end,topGain) — the two draggable dots.
    float fadeInGainAt(int visibleIndex) const {
        if (!hasFadeIn()) return 1.0f;
        const int b = visibleIndex + dataSrcOffset;                 // absolute base position
        if (b < fadeInStartBase) return 0.0f;                       // before the silent edge
        if (b >= fadeInEndBase)  return 1.0f;                       // AFTER completion = FULL (the fade only
                                                                    // affects its own [start,end] extent, not
                                                                    // the rest of the clip — see the highlight)
        const float span = static_cast<float>(fadeInEndBase - fadeInStartBase);
        const float u    = (static_cast<float>(b - fadeInStartBase) + 0.5f) / span;     // time axis 0..1
        const float midU = juce::jlimit(0.02f, 0.98f, static_cast<float>(fadeInMidBase - fadeInStartBase) / span);
        const float T = fadeInTopGain;
        const float A = (fadeInMidGain - T * midU) / (midU * (midU - 1.0f));            // parabola coeffs
        const float B = T - A;
        return juce::jlimit(0.0f, T, A * u * u + B * u);                                // 0 -> top
    }
    // Fade-OUT factor (0..1) at a visible-`data` index — absolute base domain, mirror of the above.
    float fadeOutGainAt(int visibleIndex) const {
        if (!hasFadeOut()) return 1.0f;
        const int b = visibleIndex + dataSrcOffset;
        if (b >= fadeOutEndBase)  return 0.0f;                      // at/after the silent edge
        if (b < fadeOutStartBase) return 1.0f;                      // BEFORE the ramp = FULL (the fade only
                                                                    // affects its own [start,end] extent)
        const float span = static_cast<float>(fadeOutEndBase - fadeOutStartBase);
        const float u    = (static_cast<float>(b - fadeOutStartBase) + 0.5f) / span;    // 0 (inner) .. 1 (edge)
        const float midU = juce::jlimit(0.02f, 0.98f, static_cast<float>(fadeOutMidBase - fadeOutStartBase) / span);
        const float T = fadeOutTopGain;
        const float A = (fadeOutMidGain - T * (1.0f - midU)) / (midU * (midU - 1.0f));  // parabola through (0,T),(midU,mid),(1,0)
        const float B = -T - A;
        return juce::jlimit(0.0f, T, A * u * u + B * u + T);                            // top -> 0
    }
    // Combined fade gain — the product applied to audio + the baked waveform taper.
    float getFadeGainAtPosition(int visibleIndex) const {
        if (!hasFades() || data.empty()) return 1.0f;
        return juce::jlimit(0.0f, 1.0f, fadeInGainAt(visibleIndex) * fadeOutGainAt(visibleIndex));
    }
    // Still-fading sample count WITHIN the visible window (what display/hit-test want). Derived from
    // the absolute anchors + the current window, so a cut/trim just re-windows them automatically.
    // effFadeOut yields the window to effFadeIn so the two never cross.
    int effFadeIn() const {
        if (!hasFadeIn()) return 0;
        const int len = static_cast<int>(data.size());
        return juce::jlimit(0, std::max(0, len), fadeInEndBase - dataSrcOffset);
    }
    int effFadeOut() const {
        if (!hasFadeOut()) return 0;
        const int len = static_cast<int>(data.size());
        const int fi = effFadeIn();
        const int fo = juce::jlimit(0, std::max(0, len), (dataSrcOffset + len) - fadeOutStartBase);
        return std::min(fo, std::max(0, len - fi));
    }
    // Gain at the visible window's OUTER edge for each fade (where the drawn ramp starts). A fade-in's
    // outer (left) edge is SILENCE (gain 0) whenever its start is at/after the window edge — return 0
    // EXACTLY rather than sampling the first sample's CENTRE, which on a 1-sample fade reads the midpoint
    // gain and makes the line start above the bottom corner (the "cuts off early" bug). Only a cut-off
    // fade (outer edge off-screen) reads the real partial gain off the curve.
    float fadeInEdgeGainNow()  const {
        if (!hasFadeIn() || fadeInStartBase >= dataSrcOffset) return 0.0f;
        return fadeInGainAt(0);
    }
    float fadeOutEdgeGainNow() const {
        const int len = static_cast<int>(data.size());
        if (!hasFadeOut() || fadeOutEndBase <= dataSrcOffset + len) return 0.0f;
        return fadeOutGainAt(std::max(0, len - 1));
    }
    // Curve exponent whose MIDPOINT (t=0.5) reaches gain `m` — used by the mid handle drag.
    // fade-in: m = sin(0.5^p·π/2); fade-out: m = cos(0.5^p·π/2). Solve for p, clamp to a sane range.
    static float curveFromMidGain(float m, bool fadeOut);
    // Inverse: the midpoint gain a given curve exponent reaches (for the finalize step).
    static float midGainFromCurve(float curve, bool fadeOut);
    // Minimum samples to keep BETWEEN the fade-in and fade-out so their dots never overlap on
    // screen (~20px = the dot-separation, converted at this clip's fixed scale: render scale x the
    // timeline's px-per-sample 120/44100). There is no view zoom, so this is deterministic.
    int fadeDotGapSamples() const {
        const double pxPerSample = static_cast<double>(renderScale()) * (120.0 / 44100.0);
        const int len = static_cast<int>(data.size());
        if (pxPerSample < 1e-9 || len <= 0) return 0;
        return std::min(len / 2, static_cast<int>(std::ceil(20.0 / pxPerSample)));
    }
    // The MID control point is VERTICAL-ONLY: its X is locked to the span MIDPOINT (so it can't be moved
    // left/right, and it tracks the span -> the top dot) and only its gain (Y) is user-draggable. The gain
    // is clamped to the MONOTONIC band [T*midU^2, T*midU*(2-midU)] (= [0.25T, 0.75T] at the midpoint) so the
    // parabola can never dip below 0 / bulge above T and get clamped flat — that flat-then-rise is what
    // made the curve look POINTY. Within this band it stays a SMOOTH rising curve, like the old fade.
    void clampFadeInMid();
    void clampFadeOutMid();
    // Seed the mid dot at the span center with the equal-power midpoint gain (~0.707*T), so a freshly
    // created fade looks like the old equal-power curve. Used on create + as a fallback.
    void setDefaultFadeInMid()  { fadeInMidBase  = (fadeInStartBase  + fadeInEndBase)  / 2; fadeInMidGain  = fadeInTopGain  * 0.70710678f; clampFadeInMid(); }
    void setDefaultFadeOutMid() { fadeOutMidBase = (fadeOutStartBase + fadeOutEndBase) / 2; fadeOutMidGain = fadeOutTopGain * 0.70710678f; clampFadeOutMid(); }
    // Migrate the legacy curve exponent to a mid control point (mid at center, gain = that exponent's
    // midpoint gain) so an OLD project's fade keeps its look. No-op if the fade is absent.
    void migrateFadeCurveToMid();
    // A fade narrower than a dot radius is a REST, not a fade: it renders as a short SLANTED sliver whose
    // top dot floats detached at a stale gain and stays draggable up/down. Snap any such fade to a clean
    // zero-length rest at its edge — top gain 1.0, dot pinned to the corner, mid cleared. The 8px matches
    // the interactive drag magnet (kFadeHandleR), so cut/undo/redo/load can't leave a slant the drag would
    // have prevented. Floored so span<=1 ALWAYS collapses. Idempotent.
    void collapseTinyFades();
    // Keep the two fades from crossing and tidy degenerate ones. Anchors are absolute, so (unlike the
    // old visible-length clamp) this is only needed after an EDIT or a legacy rebuild — a trim/cut just
    // re-windows the same curve and never calls this. When BOTH fades exist keep a min gap so their dots
    // never collide (fade-in wins). A LONE fade may span the whole clip.
    void clampFades();
    // One-time LOAD step: fold the retired "rigid" cut offset back into the legacy visible fade length
    // so rebuildFadeAnchorsFromLegacy sees a plain edge fade. (Exact continuity for a project saved
    // mid-rigid isn't preserved — rigid was transient/rare.) Anchors are built separately, below.
    void migrateLegacyRigidFade();
    // Rebuild the absolute fade anchors from the legacy visible edge lengths once data + dataSrcOffset
    // are materialized (old projects stored fades that way). At save time those lengths were measured
    // from the window edges (dataSrcOffset / dataSrcOffset+len), so this reproduces the same on-screen
    // fade; the curve + top gain carry over. Marks anchors loaded so it runs once.
    void rebuildFadeAnchorsFromLegacy();
};
