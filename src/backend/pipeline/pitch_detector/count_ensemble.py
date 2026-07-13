from typing import List, Optional, Tuple

import librosa
import numpy as np
from scipy.ndimage import uniform_filter1d
from scipy.signal import find_peaks, medfilt

from .params import (
    COUNT_PROMINENCE_FRACTION,
    COUNT_SMOOTH_FRAMES,
    FMAX,
    FMIN,
    FRAME_DURATION,
    HOP_LENGTH,
    ONSET_FILT_LOOKBACK_MS,
    ONSET_FILT_PITCH_ST,
    ONSET_FILT_RMS_DIP_FRAC,
    ONSET_FILT_WINDOW_MS,
    PITCH_MEDFILT_MS,
    SAMPLE_RATE,
)
from .vocal_features import _suppress_onsets_in_regions

def _medfilt_per_voiced_region(midi: np.ndarray, voiced: np.ndarray, win: int) -> np.ndarray:
    """Median-filter the MIDI contour separately within each voiced region.

    Filtering across voicing boundaries (where unvoiced frames are 0) creates
    artifacts at the boundaries; this version handles each voiced region in
    isolation.
    """
    if win % 2 == 0:
        win += 1
    out = midi.copy()
    n = midi.size
    i = 0
    while i < n:
        while i < n and not voiced[i]:
            i += 1
        if i >= n:
            break
        j = i
        while j < n and voiced[j]:
            j += 1
        if j - i >= win:
            out[i:j] = medfilt(midi[i:j], kernel_size=win)
        i = j
    return out


def _onset_count_raw(onset_env: np.ndarray, smooth: int, prominence_frac: float, min_spacing_frames: int) -> int:
    """One member of the ensemble: smoothed-prominence peak count."""
    if onset_env.size == 0:
        return 1
    env = uniform_filter1d(onset_env, size=smooth) if smooth > 1 else onset_env
    span = float(env.max() - env.min())
    if span <= 1e-9:
        return 1
    peaks, _ = find_peaks(env, distance=max(1, min_spacing_frames), prominence=span * prominence_frac)
    return max(1, peaks.size)


def _onset_count_filtered(
    onset_env: np.ndarray,
    rms: np.ndarray,
    midi_smooth: np.ndarray,
    voiced: np.ndarray,
    smooth: int,
    prominence_frac: float,
    min_spacing_frames: int,
    window_frames: int,
    pitch_change_st: float,
    lookback_frames: int,
    rms_dip_frac: float,
) -> int:
    """One member of the ensemble: smoothed-prominence peak count,
    then keep only peaks that have either a pitch change or an RMS dip
    around them. Suppresses vibrato bumps that are otherwise picked
    as onset peaks."""
    if onset_env.size == 0:
        return 1
    env = uniform_filter1d(onset_env, size=smooth) if smooth > 1 else onset_env
    span = float(env.max() - env.min())
    if span <= 1e-9:
        return 1
    peaks, _ = find_peaks(env, distance=max(1, min_spacing_frames), prominence=span * prominence_frac)
    if peaks.size == 0:
        return 1
    n_frames = onset_env.size
    kept = 0
    for k, p in enumerate(peaks):
        if k == 0:
            kept += 1
            continue
        pre_lo = max(0, int(p) - window_frames)
        pre_hi = int(p)
        post_lo = int(p)
        post_hi = min(n_frames, int(p) + window_frames)
        pre_v = voiced[pre_lo:pre_hi]
        post_v = voiced[post_lo:post_hi]
        pre_pitch = float(np.median(midi_smooth[pre_lo:pre_hi][pre_v])) if pre_v.any() else None
        post_pitch = float(np.median(midi_smooth[post_lo:post_hi][post_v])) if post_v.any() else None
        if pre_pitch is None or post_pitch is None:
            has_pitch_change = True  # voicing transition counts as a boundary
        else:
            has_pitch_change = abs(pre_pitch - post_pitch) >= pitch_change_st
        rms_lo = max(0, int(p) - lookback_frames)
        rms_hi = max(rms_lo + 1, int(p))
        if rms_hi > rms.size:
            rms_hi = rms.size
        local_rms = rms[rms_lo:rms_hi]
        has_rms_dip = False
        if local_rms.size > 0:
            local_p75 = float(np.percentile(local_rms, 75))
            if local_p75 > 1e-9 and float(local_rms.min()) <= local_p75 * rms_dip_frac:
                has_rms_dip = True
        if has_pitch_change or has_rms_dip:
            kept += 1
    return max(1, kept)


def _runs_at_threshold(midi: np.ndarray, min_run: int) -> int:
    """Count contiguous-same-MIDI runs after filtering runs < min_run frames.

    midi: int64 array. Sentinel -1 = unvoiced (skipped). Sentinels <= -2 mark
    pre-collapsed vibrato regions; each contiguous sentinel block always counts
    as exactly one note (the short-run filter is bypassed for them).
    """
    runs: List[Tuple[int, int]] = []
    i, n = 0, midi.size
    while i < n:
        if midi[i] == -1:
            i += 1
            continue
        j = i
        cur = int(midi[i])
        while j < n and int(midi[j]) == cur:
            j += 1
        runs.append((cur, j - i))
        i = j

    filtered: List[Tuple[int, int]] = []
    for pitch, length in runs:
        is_vibrato_sentinel = pitch <= -2
        if not is_vibrato_sentinel and length < min_run and filtered:
            prev_pitch, prev_len = filtered[-1]
            filtered[-1] = (prev_pitch, prev_len + length)
        else:
            filtered.append((pitch, length))

    merged: List[Tuple[int, int]] = []
    for pitch, length in filtered:
        if merged and merged[-1][0] == pitch and pitch >= 0:
            merged[-1] = (pitch, merged[-1][1] + length)
        else:
            merged.append((pitch, length))
    return max(1, len(merged))


def _semitone_run_count(
    f0: np.ndarray,
    voiced: np.ndarray,
    midi_smooth: Optional[np.ndarray] = None,
    vibrato_regions: Optional[List[Tuple[int, int]]] = None,
    sr: int = SAMPLE_RATE,
    hop_length: int = HOP_LENGTH,
) -> int:
    """M6 (clip-adaptive): semitone-quantized run counter.

    Per-clip adaptation comes from two clip-local features (no fixed
    calibration constants):

    1. **Vibrato regions** — sentinel-encoded so each region collapses to a
       single run regardless of internal MIDI flutter. `_detect_vibrato_regions`
       is already clip-adaptive via cents-residual autocorrelation.
    2. **Per-region min-run** — for each non-vibrato voiced region, the
       short-run filter uses ~1.2x the dominant cents-oscillation period of
       that region (estimated from autocorrelation in the 8-40 Hz band of
       intra-note pitch flutter). When no clear oscillation exists, a small
       3-frame floor catches sub-jitter only.

    Returns the count of distinct surviving runs (>= 1).
    """
    if f0.size == 0 or voiced is None or not bool(np.any(voiced)):
        return 1
    valid = voiced & (f0 > 0) & np.isfinite(f0)
    if not bool(np.any(valid)):
        return 1

    if midi_smooth is not None and midi_smooth.size == f0.size:
        midi_src = midi_smooth
    else:
        midi_src = np.zeros_like(f0, dtype=np.float64)
        midi_src[valid] = 12.0 * np.log2(f0[valid] / 440.0) + 69.0

    midi = np.full(f0.shape, -1, dtype=np.int64)
    midi[valid] = np.rint(midi_src[valid]).astype(np.int64)

    vib_mask = np.zeros(midi.size, dtype=bool)
    if vibrato_regions:
        sentinel = -2
        for s, e in vibrato_regions:
            s = max(0, int(s))
            e = min(int(e), midi.size)
            if e > s:
                midi[s:e] = sentinel
                vib_mask[s:e] = True
                sentinel -= 1

    # Walk voiced (non-vibrato) regions and compute a region-local min-run from
    # the autocorrelation of the cents residual. This is the per-clip adaptive
    # piece: each region picks its own jitter floor.
    fps = float(sr) / float(hop_length)
    total = 0
    i, n = 0, midi.size
    while i < n:
        if midi[i] == -1:
            i += 1
            continue
        if vib_mask[i]:
            j = i
            while j < n and vib_mask[j]:
                j += 1
            total += 1
            i = j
            continue
        j = i
        while j < n and midi[j] != -1 and not vib_mask[j]:
            j += 1
        region_midi = midi[i:j]
        if region_midi.size < 2:
            total += 1
            i = j
            continue
        # Estimate region's dominant fast-oscillation period (8-40 Hz band):
        # if present, set local min_run to ~1.2x that period; else use 3.
        local_min_run = 3
        if midi_src is not None and j - i > 6:
            seg = midi_src[i:j].astype(np.float64)
            seg = seg - float(np.mean(seg))
            ac = np.correlate(seg, seg, mode="full")[seg.size - 1:]
            if ac.size and ac[0] > 1e-9:
                ac = ac / ac[0]
                lag_lo = max(2, int(round(fps / 40.0)))
                lag_hi = min(ac.size - 1, max(lag_lo + 1, int(round(fps / 8.0))))
                if lag_hi > lag_lo:
                    band = ac[lag_lo:lag_hi + 1]
                    peak_idx = int(np.argmax(band)) + lag_lo
                    if float(band.max()) >= 0.35:
                        local_min_run = max(3, int(round(1.2 * peak_idx)))
        total += _runs_at_threshold(region_midi, local_min_run)
        i = j
    return max(1, total)


def estimate_count_signals(
    y: np.ndarray,
    sr: int,
    onset_env: np.ndarray,
    rms: np.ndarray,
    min_spacing_frames: int,
    f0: Optional[np.ndarray] = None,
    voiced: Optional[np.ndarray] = None,
    vibrato_regions: Optional[List[Tuple[int, int]]] = None,
    cep_peaks: Optional[np.ndarray] = None,
) -> Tuple[int, int, int, int, int, int, int]:
    """Return (n_raw, n_filt, n_vib_aware, n_cep_aug, ensemble, n_semitone_run,
    ambiguity).

    Slot 6 carries M6 (the semitone-run counter) for diagnostic display. Slot 7
    exposes the 5-onset spread so callers can drive per-clip adaptive thresholds.

    `vibrato_regions` and `cep_peaks` are optional inputs from the vocal-aware
    feature pipeline; when omitted the vocal-aware members degrade gracefully to the
    raw onset prominence count.
    """
    n_raw = _onset_count_raw(onset_env, COUNT_SMOOTH_FRAMES, COUNT_PROMINENCE_FRACTION, min_spacing_frames)
    if f0 is None or voiced is None:
        f0_local, _, _ = librosa.pyin(
            y, fmin=FMIN, fmax=FMAX, sr=sr, hop_length=HOP_LENGTH, fill_na=0.0,
        )
        voiced_local = (f0_local > 0) & np.isfinite(f0_local)
        f0 = f0_local
        voiced = voiced_local
    midi = np.zeros_like(f0, dtype=np.float64)
    midi[voiced] = 12.0 * np.log2(f0[voiced] / 440.0) + 69.0
    mf_win = max(3, int(round((PITCH_MEDFILT_MS / 1000.0) / FRAME_DURATION)))
    midi_smooth = _medfilt_per_voiced_region(midi, voiced, mf_win)
    window_frames = max(1, int(round((ONSET_FILT_WINDOW_MS / 1000.0) / FRAME_DURATION)))
    lookback_frames = max(1, int(round((ONSET_FILT_LOOKBACK_MS / 1000.0) / FRAME_DURATION)))
    n_filt = _onset_count_filtered(
        onset_env, rms, midi_smooth, voiced,
        smooth=5, prominence_frac=0.20,
        min_spacing_frames=min_spacing_frames,
        window_frames=window_frames,
        pitch_change_st=ONSET_FILT_PITCH_ST,
        lookback_frames=lookback_frames,
        rms_dip_frac=ONSET_FILT_RMS_DIP_FRAC,
    )
    # Existing 5-member ensemble (unchanged).
    members = [
        _onset_count_raw(onset_env, 5, 0.20, min_spacing_frames),
        _onset_count_raw(onset_env, 7, 0.15, min_spacing_frames),
        _onset_count_raw(onset_env, 3, 0.15, min_spacing_frames),
        _onset_count_filtered(
            onset_env, rms, midi_smooth, voiced,
            smooth=5, prominence_frac=0.20,
            min_spacing_frames=min_spacing_frames,
            window_frames=window_frames,
            pitch_change_st=ONSET_FILT_PITCH_ST,
            lookback_frames=lookback_frames,
            rms_dip_frac=ONSET_FILT_RMS_DIP_FRAC,
        ),
        _onset_count_filtered(
            onset_env, rms, midi_smooth, voiced,
            smooth=7, prominence_frac=0.20,
            min_spacing_frames=min_spacing_frames,
            window_frames=window_frames,
            pitch_change_st=ONSET_FILT_PITCH_ST,
            lookback_frames=lookback_frames,
            rms_dip_frac=ONSET_FILT_RMS_DIP_FRAC,
        ),
    ]

    # NEW: vibrato-aware count — raw peaks after suppressing vibrato cycles.
    env_smooth = uniform_filter1d(onset_env, size=5) if onset_env.size else onset_env
    raw_peaks_for_aware: np.ndarray
    if env_smooth.size:
        span = float(env_smooth.max() - env_smooth.min())
        prom = max(1e-9, span * 0.20)
        rp, _ = find_peaks(env_smooth, distance=max(1, min_spacing_frames), prominence=prom)
        raw_peaks_for_aware = rp
    else:
        raw_peaks_for_aware = np.array([], dtype=int)
    if vibrato_regions:
        vib_suppressed = _suppress_onsets_in_regions(raw_peaks_for_aware, vibrato_regions, onset_env)
        n_vib_aware = max(1, int(vib_suppressed.size))
    else:
        n_vib_aware = max(1, int(raw_peaks_for_aware.size))

    # NEW: cepstral-augmented count — union of raw onset peaks and cepstral
    # peaks, deduplicated under the min-spacing rule, then vibrato-suppressed.
    if cep_peaks is not None and cep_peaks.size:
        union = np.unique(np.concatenate([raw_peaks_for_aware, cep_peaks])).astype(int)
        if union.size:
            safe = np.minimum(union, max(0, onset_env.size - 1))
            order = np.argsort(onset_env[safe])[::-1]
            kept: List[int] = []
            for idx in union[order]:
                if all(abs(int(idx) - int(k)) >= min_spacing_frames for k in kept):
                    kept.append(int(idx))
            kept_arr = np.array(sorted(kept), dtype=int)
            if vibrato_regions:
                kept_arr = _suppress_onsets_in_regions(kept_arr, vibrato_regions, onset_env)
            n_cep_aug = max(1, int(kept_arr.size))
        else:
            n_cep_aug = n_vib_aware
    else:
        n_cep_aug = n_vib_aware

    # Ensemble: 5 onset-prominence members only. n_vib_aware / n_cep_aug are computed for
    # diagnostics but don't drive the count — from first principles they fire on the wrong clips.
    members_weighted: List[int] = list(members)
    ensemble_mean = int(np.clip(round(float(np.mean(members_weighted))), 1, 200))

    # Ambiguity-aware fallback: when the raw onset-smoothing variants disagree widely (the audio is
    # acoustically ambiguous about the note count), use the median of a broader 5-variant span
    # instead of the weighted mean.
    extra_variants = [
        _onset_count_raw(onset_env, 9, 0.20, min_spacing_frames),
        _onset_count_raw(onset_env, 15, 0.20, min_spacing_frames),
    ]
    all_onset = members[:3] + extra_variants  # 5 raw smoothings
    ambiguity = max(all_onset) - min(all_onset)
    if ambiguity > 5:
        ensemble = int(np.clip(int(np.median(all_onset)), 1, 200))
    else:
        ensemble = ensemble_mean

    # M6 (clip-adaptive): diagnostic only. Reuses smoothed MIDI + detected vibrato regions,
    # returned as the 6th tuple slot; the override gate uses M7 (tri-tracker consensus) as the
    # primary signal, not this.
    n_semitone_run = _semitone_run_count(
        f0, voiced,
        midi_smooth=midi_smooth,
        vibrato_regions=vibrato_regions,
    )

    # Expose `ambiguity` (the 5-onset spread) as the 7th slot so callers can drive per-clip
    # adaptive thresholds — tri_tracker uses it as the consensus tolerance, and the override gate
    # uses it to decide when the classical estimate is uncertain enough to consult M7.
    return n_raw, n_filt, n_vib_aware, n_cep_aug, ensemble, n_semitone_run, int(ambiguity)
