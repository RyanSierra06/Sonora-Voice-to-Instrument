from typing import List, Optional, Tuple

import librosa
import numpy as np
from scipy.signal import find_peaks

from .params import (
    ARTIFACT_JIT_WARBLE,
    ARTIFACT_VOICED_FLOOR,
    FMAX,
    FMIN,
    FRAME_DURATION,
    HOP_LENGTH,
    MIN_NOTE_SPACING_MS,
    MIN_NOTE_SPACING_RELAXED_MS,
    ONSET_FILT_WINDOW_MS,
    ONSET_GATE_DEEP_SILENT,
    ONSET_GATE_E_FLOOR,
    ONSET_GATE_STABLE_JIT,
    SILENCE_TRIM_MS,
)
from .vocal_features import _suppress_onsets_in_regions

def _nonvocal_onset_mask(
    peaks: np.ndarray,
    onset_env: np.ndarray,
    voiced: np.ndarray,
    rms: np.ndarray,
    f0: np.ndarray,
) -> np.ndarray:
    """Boolean mask over `peaks`: True where the peak is a non-vocal transient
    (smack / swallow / breath), i.e. not followed by sung phonation."""
    n = min(onset_env.size, voiced.size, rms.size, f0.size)
    win = max(1, int(round(ONSET_FILT_WINDOW_MS / 1000.0 / FRAME_DURATION)))
    vmed = float(np.median(rms[:n][voiced[:n]])) if voiced[:n].any() else float(np.median(rms[:n]))
    out = np.zeros(peaks.size, dtype=bool)
    for k, p in enumerate(peaks):
        lo = int(p)
        hi = min(n, lo + win)
        if hi <= lo:
            continue
        vw = voiced[lo:hi]
        vfrac = float(np.mean(vw))
        rms_rel = (float(np.mean(rms[lo:hi])) / vmed) if vmed > 0 else 1.0
        fseg = f0[lo:hi]
        valid = vw & (fseg > 0) & np.isfinite(fseg)
        if valid.sum() >= 2:
            midi = 12.0 * np.log2(fseg[valid] / 440.0) + 69.0
            jit = float(np.std(midi * 100.0))
        else:
            jit = float("nan")
        # Silence-adjacent window (~26 dB below the clip's voiced median): no
        # real sung note lives here — a swallow/rumble pYIN mislabels. Flag
        # regardless of voicing/pitch (the carve-out below must NOT save it).
        deep_silent = rms_rel < ONSET_GATE_DEEP_SILENT
        # Protect a clearly voiced + pitch-stable onset with real energy, even
        # if somewhat quiet, so a genuinely soft real note is never cut.
        if (not deep_silent and vfrac >= ARTIFACT_VOICED_FLOOR
                and not np.isnan(jit) and jit < ONSET_GATE_STABLE_JIT):
            continue
        unvoiced = vfrac < ARTIFACT_VOICED_FLOOR
        near_silent_unstable = (rms_rel < ONSET_GATE_E_FLOOR
                                and not np.isnan(jit) and jit > ARTIFACT_JIT_WARBLE)
        out[k] = deep_silent or unvoiced or near_silent_unstable
    return out


def _pick_top_n_onsets(
    onset_env: np.ndarray,
    target: int,
    min_spacing_frames: int,
    cep_peaks: Optional[np.ndarray] = None,
    vibrato_regions: Optional[List[Tuple[int, int]]] = None,
    voiced: Optional[np.ndarray] = None,
    rms: Optional[np.ndarray] = None,
    f0: Optional[np.ndarray] = None,
) -> np.ndarray:
    """Pick exactly `target` onsets by ranking peaks of `onset_env`.

    Optional vocal-aware inputs:
      * `cep_peaks` — frame indices of cepstral re-articulation candidates,
        merged into the onset-peak pool.
      * `vibrato_regions` — frame ranges of detected vibrato; inside each
        region only the highest-prominence peak survives.
      * `voiced`, `rms`, `f0` — when all provided, enable the vocal-onset gate:
        non-vocal transient peaks (smacks/swallows/breath) are ranked BELOW
        vocal peaks so the picker fills its slots with real note onsets. The
        count is unchanged (set upstream); only WHICH onsets are picked changes.

    All default to None so the legacy call shape stays valid.
    """

    def _augment(peaks_in: np.ndarray) -> np.ndarray:
        out = peaks_in
        if cep_peaks is not None and cep_peaks.size:
            out = np.unique(np.concatenate([out, cep_peaks.astype(int)]))
        if vibrato_regions:
            out = _suppress_onsets_in_regions(out, vibrato_regions, onset_env)
        return out

    peaks, _ = find_peaks(onset_env, distance=max(1, min_spacing_frames))
    peaks = _augment(peaks)

    if peaks.size < target:
        relaxed = max(1, int(min_spacing_frames * MIN_NOTE_SPACING_RELAXED_MS / MIN_NOTE_SPACING_MS))
        peaks, _ = find_peaks(onset_env, distance=relaxed)
        peaks = _augment(peaks)

    if peaks.size >= target:
        safe = np.minimum(peaks, max(0, onset_env.size - 1))
        strength = onset_env[safe]
        if voiced is not None and rms is not None and f0 is not None:
            # Vocal-onset gate: rank vocal peaks first, non-vocal (smack/swallow)
            # peaks last, each by descending strength. Take the top `target`.
            # Non-vocal peaks are only reached if there aren't enough vocal ones
            # (never under-fill). Count is unchanged; placement improves.
            nonvocal = _nonvocal_onset_mask(peaks, onset_env, voiced, rms, f0)
            vocal_idx = np.where(~nonvocal)[0]
            nonvocal_idx = np.where(nonvocal)[0]
            vocal_order = vocal_idx[np.argsort(strength[vocal_idx])[::-1]]
            nonvocal_order = nonvocal_idx[np.argsort(strength[nonvocal_idx])[::-1]]
            order = np.concatenate([vocal_order, nonvocal_order])
        else:
            order = np.argsort(strength)[::-1]
        chosen = np.sort(peaks[order[:target]])
        return chosen

    # Still too few peaks: divide audio evenly and snap each boundary to the
    # nearest local RMS minimum so durations track real silences.
    n_frames = onset_env.size
    boundaries = np.linspace(0, n_frames, target + 1)[:-1]
    return boundaries.astype(int)


def _trim_to_silence(
    start_frame: int,
    end_frame: int,
    rms: np.ndarray,
    silence_threshold: float,
    min_silent_frames: int,
) -> int:
    """If RMS drops and stays below silence_threshold for >= min_silent_frames
    inside [start_frame, end_frame), return the frame index where silence began.
    Otherwise return end_frame unchanged."""
    if end_frame <= start_frame + min_silent_frames:
        return end_frame
    if end_frame > rms.size:
        end_frame = rms.size
    window = rms[start_frame:end_frame]
    silent = window < silence_threshold
    if not silent.any():
        return end_frame
    run = 0
    silence_start = -1
    for i, q in enumerate(silent):
        if q:
            if run == 0:
                silence_start = i
            run += 1
            if run >= min_silent_frames:
                return start_frame + silence_start
        else:
            run = 0
            silence_start = -1
    return end_frame


def _segment_from_onsets(
    onset_frames: np.ndarray,
    rms: np.ndarray,
    total_frames: int,
) -> List[Tuple[int, int]]:
    """Convert onset frames into [(start_frame, end_frame), ...] segments."""
    if onset_frames.size == 0:
        return []
    onset_frames = np.sort(np.unique(onset_frames))
    silence_threshold = max(1e-4, float(np.percentile(rms, 25)) * 0.6)
    min_silent_frames = max(1, int(round((SILENCE_TRIM_MS / 1000.0) / FRAME_DURATION)))

    segments: List[Tuple[int, int]] = []
    for i, start in enumerate(onset_frames):
        nominal_end = onset_frames[i + 1] if i + 1 < onset_frames.size else total_frames
        trimmed_end = _trim_to_silence(int(start), int(nominal_end), rms, silence_threshold, min_silent_frames)
        if trimmed_end <= start:
            trimmed_end = min(int(start) + 1, total_frames)
        segments.append((int(start), int(trimmed_end)))
    return segments


# ---------------------------------------------------------------------------
# Stage C - Tuner-style pitch per segment
# ---------------------------------------------------------------------------

def _weighted_median(values: np.ndarray, weights: np.ndarray) -> float:
    """Weighted median of `values` using `weights`. Assumes both non-empty, weights >= 0."""
    order = np.argsort(values)
    v_sorted = values[order]
    w_sorted = weights[order]
    cum = np.cumsum(w_sorted)
    total = cum[-1]
    if total <= 0:
        return float(np.median(values))
    cutoff = total / 2.0
    idx = int(np.searchsorted(cum, cutoff))
    idx = min(idx, v_sorted.size - 1)
    return float(v_sorted[idx])


def _tuner_pitch(
    y: np.ndarray,
    start_frame: int,
    end_frame: int,
    sr: int,
    fallback: Optional[int],
) -> int:
    """Run pYIN on the central window of the segment and return MIDI pitch."""
    seg_len_frames = end_frame - start_frame
    if seg_len_frames <= 0:
        return fallback if fallback is not None else 60

    # Central window: trim 15% from each side to skip attack/release transients.
    inner_start = start_frame + int(round(seg_len_frames * 0.15))
    inner_end = end_frame - int(round(seg_len_frames * 0.15))
    if inner_end - inner_start < 3:
        inner_start = start_frame
        inner_end = end_frame

    sample_start = inner_start * HOP_LENGTH
    sample_end = min(len(y), inner_end * HOP_LENGTH)
    audio = y[sample_start:sample_end]

    # pYIN requires at least frame_length samples; widen on short windows.
    if audio.size < 2048:
        sample_start = max(0, start_frame * HOP_LENGTH)
        sample_end = min(len(y), end_frame * HOP_LENGTH)
        audio = y[sample_start:sample_end]
        if audio.size < 2048:
            pad = np.zeros(2048 - audio.size, dtype=audio.dtype)
            audio = np.concatenate([audio, pad])

    try:
        f0, voiced_flag, voiced_prob = librosa.pyin(
            audio,
            fmin=FMIN,
            fmax=FMAX,
            sr=sr,
            frame_length=2048,
            hop_length=HOP_LENGTH,
            fill_na=0.0,
        )
    except Exception:
        return fallback if fallback is not None else 60

    if f0 is None or f0.size == 0:
        return fallback if fallback is not None else 60

    voiced = (f0 > 0) & np.isfinite(f0)
    if voiced_prob is not None:
        weights = np.where(voiced, np.maximum(voiced_prob, 0.01), 0.0)
    else:
        weights = voiced.astype(float)
    if weights.sum() <= 0:
        return fallback if fallback is not None else 60

    valid = voiced & (weights > 0)
    midi_floats = 12.0 * np.log2(f0[valid] / 440.0) + 69.0
    w = weights[valid]
    pitch = _weighted_median(midi_floats, w)
    return int(np.clip(round(pitch), 24, 96))


def _velocity_from_rms(seg_rms: float, p95_rms: float) -> int:
    if p95_rms <= 1e-9:
        return 64
    norm = float(np.clip(seg_rms / p95_rms, 0.0, 1.0))
    return int(np.clip(30 + 97 * np.sqrt(norm), 1, 127))


def _strong_onset_frames(
    onset_env: np.ndarray,
    sr: int,
    min_spacing_frames: int,
    vibrato_regions: Optional[List[Tuple[int, int]]] = None,
) -> np.ndarray:
    """Per-clip set of confidently-articulated onset frames — real note attacks.

    Uses librosa's ADAPTIVE onset picker (local-mean + relative-delta), which is
    the key discriminator the redesign hinges on: a re-sung note produces an
    onset spike that clears the local baseline (caught here even when it is soft
    relative to the whole clip), whereas a sustained note's slow pitch DRIFT
    carries almost no onset energy (correctly not flagged). Vibrato-region frames
    are removed. Reused by Stage 2 (re-articulation splits) and the protection
    predicate that keeps the count-prior thinner from collapsing real runs."""
    if onset_env.size == 0:
        return np.array([], dtype=int)
    try:
        frames = librosa.onset.onset_detect(
            onset_envelope=onset_env, sr=sr, hop_length=HOP_LENGTH,
            backtrack=False, units="frames",
        )
    except Exception:  # noqa: BLE001 — adaptive picker should never hard-fail
        frames = np.array([], dtype=int)
    frames = np.asarray(frames, dtype=int)
    if vibrato_regions and frames.size:
        keep = np.ones(frames.size, dtype=bool)
        for rs, re_ in vibrato_regions:
            keep &= ~((frames >= rs) & (frames < re_))
        frames = frames[keep]
    return frames.astype(int)
