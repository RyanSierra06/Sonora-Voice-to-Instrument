import os
from typing import Dict, List, Optional

import librosa
import numpy as np
from ..audio.audio_load_cache import load_audio

from .params import (
    FRAME_DURATION,
    HOP_LENGTH,
    M16_LEAP_RATE_MIN_HZ,
    M16_MIN_MB_SF_NOVELS_FOR_CEP,
    M16_NOVELTY_TOLERANCE_MS,
    M16_VOICED_DURATION_MIN_S,
    MIN_NOTE_SPACING_MS,
    NoteEvent,
    R25_AUG_SMOOTH_EXTRA,
    RMS_FRAME,
    RMS_HOP,
    SAMPLE_RATE,
    SYLLABLE_RATE_SUSTAINED_HZ,
)
from .bubble_path import _detect_notes_bubble_first
from .contour_energy import _recover_arpeggios_in_long_segments, _recover_missed_energy_blobs
from .contour_path import _detect_notes_contour_first, _drop_leading_octave_hallucination, _segment_by_pitch_contour
from .count_surface import _estimate_count_fused
from .artifact_filters import _filter_artifact_phantoms, _filter_leading_transient, _filter_pitch_outliers, _filter_sustained_short_notes, _silence_near_silent_artifacts
from .bump_filters import _build_m16_augmented_frames, _filter_envelope_bumps_in_consistent_clips, _filter_envelope_bumps_typea, _filter_typec_same_pitch_sandwich
from .note_splitting import _split_long_segments_by_pitch, _split_long_segments_by_pitch_typec
from .multiband import _m16_augment_onset_env, _m16_baseline_onset_peaks, _m16_multiband_peaks, _m16_spectral_flux_peaks, _r23_audit_consume
from .preprocess import _highpass, _normalize_loudness
from .segmentation import _pick_top_n_onsets, _segment_from_onsets, _strong_onset_frames, _tuner_pitch, _velocity_from_rms
from .vocal_features import _cepstral_rearticulation_onsets

# ---------------------------------------------------------------------------
# Public entry point
# ---------------------------------------------------------------------------

def detect_notes(
    audio_path: str,
    sensitivity: float = 0.7,  # noqa: ARG001 — kept for backward compatibility
    fast_pitch: bool = False,
) -> List[NoteEvent]:
    """Detect notes from an audio file.

    Args:
        audio_path: Path to a WAV (or any librosa-readable) file.
        sensitivity: Backward-compat no-op. Reserved for future use.
        fast_pitch: When True, read per-note pitch from the full-clip pYIN contour
            instead of a fresh per-segment pyin (much faster — used by the note
            editor's detect_only). Segmentation/count are unchanged. The conversion
            path leaves this False so its tuned pitch reads never change.

    Returns:
        List of NoteEvent(start, end, pitch, velocity), ordered by start time.
    """
    y, sr = load_audio(audio_path, sr=SAMPLE_RATE, mono=True)
    if y.size == 0:
        return []

    y = _normalize_loudness(y)
    y = _highpass(y, sr, cutoff=60.0)

    onset_env = librosa.onset.onset_strength(y=y, sr=sr, hop_length=HOP_LENGTH)
    rms = librosa.feature.rms(y=y, frame_length=RMS_FRAME, hop_length=RMS_HOP)[0]
    total_frames = min(onset_env.size, rms.size)
    if total_frames == 0:
        return []
    onset_env = onset_env[:total_frames]
    rms = rms[:total_frames]

    # Envelope-first ("bubble") path — the default backend. Segments notes directly from the RMS
    # energy envelope (one bubble = one note, with a conservative legato split), bypassing the
    # count ensemble and phantom-filter cascade, and degrades gracefully (silence/noise/DC ->
    # 0 notes). Set VTI_BUBBLE_FIRST=0 to fall back to the count-ensemble detector below.
    # See _detect_notes_bubble_first.
    if os.environ.get("VTI_BUBBLE_FIRST", "1") != "0":
        return _detect_notes_bubble_first(y, sr, onset_env, rms, total_frames, fast_pitch=fast_pitch)

    min_spacing_frames = max(1, int(round((MIN_NOTE_SPACING_MS / 1000.0) / FRAME_DURATION)))

    # Phase B helpers (_hpss_split, _detect_vibrato_regions, _cepstral_rearticulation_onsets) are
    # imported for a future learned model but not used in the count path — their first-principles
    # thresholds don't discriminate the hard cases without test-set tuning.
    n_notes, ctype, f0, voiced, feat = _estimate_count_fused(y, sr, onset_env, rms, min_spacing_frames)
    # Consume the narrow-plateau audit-result side-channel set by _estimate_count_dynamic during
    # the baseline pass. -1 if the audit did not fire.
    r23_audit_frame = _r23_audit_consume()
    if n_notes <= 0:
        return []

    # M16: onset-augmentation for type-A surface-saturated clips.
    # Gate: type==A AND onset peak count equals the baseline note count
    # (i.e. picker is bumped against the onset detector's ceiling) AND clip
    # features (voiced duration, leap rate) indicate a long leap-heavy
    # passage where re-articulations are expected. When the gate fires,
    # augment onset_env with multi-band + spectral-flux novel peaks and
    # re-estimate the count. Partial-rescue mechanism: cascade still filters
    # phantom-style augmented notes, so reach is approximately +4 not full
    # gap closure. See round21_augment_verify.py for the variant sweep
    # (V15 shipped).
    # R22: novel_frames + per-frame source bitmask, populated only if M16
    # augmentation actually fires AND improves the count. Empty default
    # means downstream cascade-bypass logic is a no-op.
    novel_frames: np.ndarray = np.array([], dtype=int)
    novel_sources: Dict[int, int] = {}
    if ctype == "A":
        baseline_pks = _m16_baseline_onset_peaks(onset_env, min_spacing_frames)
        if (baseline_pks.size == n_notes
                and feat.voiced_duration_s > M16_VOICED_DURATION_MIN_S
                and feat.leap_rate_hz > M16_LEAP_RATE_MIN_HZ
                and feat.syllable_rate_hz > SYLLABLE_RATE_SUSTAINED_HZ):
            mb_pks = _m16_multiband_peaks(y, sr, min_spacing_frames)
            sf_pks = _m16_spectral_flux_peaks(y, sr, min_spacing_frames)
            # Add cepstral re-articulation peaks (S1) to the augmentation pool. The cepstral signal
            # has FP risk on legato clips, but the M16 gate (voiced>4s + leap_rate>1) excludes those.
            # Source bit 4 represents S1 in the confidence bitmask.
            cep_pks = _cepstral_rearticulation_onsets(y, sr, HOP_LENGTH, rms)
            tol_frames = max(1, int(round(M16_NOVELTY_TOLERANCE_MS / 1000.0 / FRAME_DURATION)))
            # Gate cep opt-in on mb/sf novelty: count mb/sf peaks not within tol_frames of a baseline peak.
            mb_sf_arrs = [a for a in (mb_pks, sf_pks) if a.size]
            mb_sf_novel_count = 0
            if mb_sf_arrs:
                mb_sf_pool = np.unique(np.concatenate(mb_sf_arrs).astype(int))
                if baseline_pks.size:
                    for p in mb_sf_pool:
                        if np.min(np.abs(baseline_pks - p)) > tol_frames:
                            mb_sf_novel_count += 1
                else:
                    mb_sf_novel_count = mb_sf_pool.size
            if mb_sf_novel_count >= M16_MIN_MB_SF_NOVELS_FOR_CEP:
                aug_arrs = [a for a in (mb_pks, sf_pks, cep_pks) if a.size]
            else:
                aug_arrs = mb_sf_arrs
            if aug_arrs:
                aug_pool = np.unique(np.concatenate(aug_arrs).astype(int))
                onset_env_aug, novel_arr_local = _m16_augment_onset_env(
                    onset_env, aug_pool, baseline_pks, tol_frames,
                )
                if novel_arr_local.size > 0:
                    n_notes_aug, ctype_aug, f0_aug, voiced_aug, feat_aug = _estimate_count_fused(
                        y, sr, onset_env_aug, rms, min_spacing_frames,
                        smooth_override=R25_AUG_SMOOTH_EXTRA,
                    )
                    # R23: consume the audit-result for the augmented pass.
                    r23_audit_frame_aug = _r23_audit_consume()
                    if n_notes_aug > n_notes:
                        n_notes = n_notes_aug
                        ctype = ctype_aug
                        f0 = f0_aug
                        voiced = voiced_aug
                        feat = feat_aug
                        onset_env = onset_env_aug
                        novel_frames = novel_arr_local
                        # The downstream picker runs on the augmented env, so
                        # the audit-frame must come from the augmented pass too.
                        r23_audit_frame = r23_audit_frame_aug
                        mb_set = set(int(p) for p in mb_pks.tolist())
                        sf_set = set(int(p) for p in sf_pks.tolist())
                        cep_set = set(int(p) for p in cep_pks.tolist())
                        novel_sources = {
                            int(f): ((1 if int(f) in mb_set else 0)
                                   | (2 if int(f) in sf_set else 0)
                                   | (4 if int(f) in cep_set else 0))
                            for f in novel_arr_local
                        }

    p95_rms = float(np.percentile(rms, 95)) if rms.size else 0.0

    # Full contour-first path: OPT-IN only (VTI_CONTOUR_FIRST=1). As a global
    # default it was too granular for normal/sustained singing — it tracked pitch
    # wobble as new notes, re-articulated held notes, and shifted notes on small
    # inconsistencies (shaky). The legacy count-anchored path below is the stable
    # default; the targeted arpeggio recovery near the end of this function brings
    # back the contour's fast-run benefit WITHOUT that shakiness.
    if os.environ.get("VTI_CONTOUR_FIRST") == "1":
        _cf = _detect_notes_contour_first(
            y, sr, f0, voiced, rms, onset_env, feat, ctype, p95_rms,
            n_notes, min_spacing_frames,
        )
        if _cf is not None:
            return _cf

    # Type M (mixed melodic): transcribe from the pitch CONTOUR, not the onset-strength picker. On
    # a melodic line the picker spends its N slots on the loudest attacks and mis-places the quiet
    # ones. `_segment_by_pitch_contour` segments the clip's own f0 contour into the N most salient
    # stable-pitch plateaus, so the output traces the sung melody. The count stays anchored to
    # n_notes; only placement changes. Bypasses the onset-pick + phantom cascade and is
    # energy-gated, so it emits no silent artifacts.
    if ctype == "M":
        contour_notes = _segment_by_pitch_contour(f0, voiced, rms, n_notes, p95_rms)
        # Use the contour transcription only when it can represent the full target count as
        # distinct pitch plateaus (len == n_notes). Fast phrases and repeated same-pitch runs have
        # no pitch transition to segment on, so the contour collapses to fewer notes — there, fall
        # back to the onset-strength picker, which keys off each articulation's attack.
        if len(contour_notes) == n_notes:
            # Count-neutral safety only (no note-dropping filters): silence any
            # residual near-silent artifact so the count stays at n_notes.
            return _silence_near_silent_artifacts(contour_notes, f0, voiced, rms)
        # else fall through to the onset path

    # Vocal-onset gate: keep lip-smacks / swallows / breath transients (strong percussive peaks)
    # from being picked as note onsets. Scoped to sustained types (S/V), where the downstream
    # splitters/filters are light so the gate is count-safe; type-A/C phantom calibration is tuned
    # to the ungated pick order, and type M takes the contour path above.
    if ctype in ("S", "V"):
        onset_frames = _pick_top_n_onsets(onset_env, n_notes, min_spacing_frames,
                                          voiced=voiced, rms=rms, f0=f0)
    else:
        onset_frames = _pick_top_n_onsets(onset_env, n_notes, min_spacing_frames)
    if onset_frames.size == 0:
        return []

    segments = _segment_from_onsets(onset_frames, rms, total_frames)
    if not segments:
        return []

    notes: List[NoteEvent] = []
    prev_pitch: Optional[int] = None
    for start_frame, end_frame in segments:
        start_time = start_frame * FRAME_DURATION
        end_time = end_frame * FRAME_DURATION
        if end_time <= start_time:
            end_time = start_time + FRAME_DURATION

        pitch = _tuner_pitch(y, start_frame, end_frame, sr, prev_pitch)
        seg_rms = float(np.mean(rms[start_frame:end_frame])) if end_frame > start_frame else 0.0
        velocity = _velocity_from_rms(seg_rms, p95_rms)
        notes.append(NoteEvent(start=start_time, end=end_time, pitch=pitch, velocity=velocity))
        prev_pitch = pitch

    # R22: build frame-keyed M16-augmented-confidence map for cascade bypass.
    # Tagging is by FRAME, not by note index, so it survives M2/M5/M8/M1/
    # M7/M9 dropping/splitting notes before M11 runs. Empty map => no-op.
    m16_augmented_frames: Dict[int, str] = _build_m16_augmented_frames(
        notes, rms, novel_frames, novel_sources,
    )
    # R23: merge any R23-audit-promoted frame into the same map at HIGH
    # confidence. The audit's three per-clip-relative gates (cell-ratio,
    # voicing, RMS) are equivalent in strictness to the R22 HIGH tier
    # (sources_hit==2 + rms_support>=floor), so the frame carries the same
    # bypass weight downstream.
    if r23_audit_frame >= 0:
        m16_augmented_frames[int(r23_audit_frame)] = "HIGH"

    # Post-detection cleanup. All filters are clip-adaptive and threshold-justified by vocal
    # physiology.
    #
    # Order rationale:
    #  - M2 first so the pitch-median baseline inside long segments isn't
    #    poisoned by outliers when M5/M8 runs.
    #  - M5 splits long segments by sustained pitch deviation (S/V only).
    #  - M8 same idea but type-C with tighter thresholds (full semitone,
    #    1.0s absolute floor, single iteration).
    #  - M10 (bounded iter-2 of M8 worker, type-C only) adds at most one
    #    further split per clip on the highest-ratio surviving segment.
    #  - M1 then drops any sub-50ms artifacts (including any tiny
    #    sub-segments produced by M5/M8, though their splits are typically
    #    long).
    #  - M7 / M9 interpret final inter-onset spacing (M7 fires on tight-
    #    distribution clips ratio<2.0; M9 is the type-A complement for
    #    slightly-looser distributions ratio<3.5 with two extra pitch-
    #    stability protective gates).
    #  - Group A: one unified clip-adaptive pass (_filter_artifact_phantoms) covering the five
    #    type-A phantom morphologies M11–M15. Runs last so it sees the final inter-onset
    #    distribution; internally it applies the drop ordering cluster -> warble -> leap ->
    #    short-jittery -> breath-on-survivors.
    notes = _filter_leading_transient(notes, voiced, rms)                           # M16b — leading bump
    notes = _filter_pitch_outliers(notes)                                           # M2
    notes = _split_long_segments_by_pitch(notes, f0, voiced, y, sr, rms, p95_rms, ctype)        # M5
    notes = _split_long_segments_by_pitch_typec(notes, f0, voiced, y, sr, rms, p95_rms, ctype)  # M8
    notes = _filter_sustained_short_notes(notes, ctype)                             # M1

    # Calibration hook (no-op unless VTI_CAPTURE_DIR is set): dump the note set plus clip-local
    # context at a named cascade point for offline analysis. Zero cost when the env var is unset.
    def _capture(tag: str, note_list: List[NoteEvent]) -> None:
        import os as _os
        _cap_dir = _os.environ.get("VTI_CAPTURE_DIR")
        if not _cap_dir:
            return
        import pickle as _pickle
        _name = _os.environ.get("VTI_CAPTURE_NAME", "clip")
        suffix = "" if tag == "preA" else f"_{tag}"
        with open(_os.path.join(_cap_dir, f"{_name}{suffix}.pkl"), "wb") as _fh:
            _pickle.dump(
                {"notes": list(note_list), "f0": f0, "voiced": voiced, "rms": rms,
                 "feat": feat, "ctype": ctype, "y": y, "sr": sr, "p95_rms": p95_rms,
                 "m16_augmented_frames": dict(m16_augmented_frames)}, _fh,
            )

    _capture("preC", notes)  # entering the envelope-bump block (M7/M9/M17)
    notes = _filter_envelope_bumps_in_consistent_clips(notes, feat, rms=rms, m16_augmented_frames=m16_augmented_frames, voiced=voiced)  # M7 + R23 bypass
    notes = _filter_envelope_bumps_typea(notes, feat, f0, voiced, ctype)            # M9
    notes = _filter_typec_same_pitch_sandwich(notes, f0, voiced, ctype)             # M17

    _capture("preA", notes)  # entering Group A (unified M11–M15)

    # Group A: one unified clip-adaptive pass covering the five phantom morphologies M11–M15.
    # The individual M11–M15 functions remain in this file (unreferenced) for audit/revert.
    notes = _filter_artifact_phantoms(notes, f0, voiced, rms, feat, ctype,
                                      m16_augmented_frames=m16_augmented_frames)  # M11–M15 unified

    # Two targeted fixes, opt-out via VTI_ARP_RECOVERY=0:
    #  1. Drop a leading octave-isolated pYIN slip (a hallucinated first note). Leading-note-only
    #     vs the rest-of-clip median, so real mid-phrase octave leaps are never touched.
    #  2. Re-split a long segment ONLY when the picker collapsed a wide-span, leap-heavy run
    #     (arpeggio) into it — sustained notes, trills, and pitch drift fail the span/leap gate
    #     and are untouched, restoring collapsed end-arpeggio detail without contour-path shakiness.
    if os.environ.get("VTI_ARP_RECOVERY", "1") != "0":
        notes = _drop_leading_octave_hallucination(notes)
        # Coverage guarantee: every distinct energy blob becomes at least one note
        # (catches whole notes the onset picker dropped). Additive — covered clips
        # are unchanged.
        notes = _recover_missed_energy_blobs(notes, rms, y, sr, p95_rms)
        _arp_onsets = _strong_onset_frames(onset_env, sr, min_spacing_frames)
        notes = _recover_arpeggios_in_long_segments(notes, f0, voiced, y, sr, rms, p95_rms, _arp_onsets)

    # R27: silence (don't drop) near-silent non-vocal artifacts that survive as
    # notes — e.g. a swallow/rumble that the M5 splitter carved out of a near-
    # silent rest. Count-neutral: the note stays (count unchanged) but renders
    # inaudible, so the conversion does not play swallows/lip-noise.
    notes = _silence_near_silent_artifacts(notes, f0, voiced, rms)

    return notes
