from typing import List, Tuple

import librosa
import numpy as np
from scipy.ndimage import uniform_filter1d
from scipy.signal import find_peaks

from .params import (
    HOP_LENGTH,
    M16_BUMP_HEIGHT_FACTOR,
    M16_BUMP_SIGMA_FRAMES,
    M16_MULTIBAND_MEL_BANDS,
    M16_PROM_FRAC,
    M16_STFT_NFFT,
)

# R23 audit-result side-channel. `_picker_narrow_plateau_audit` writes the
# frame index of the promoted peak (or -1) here; `detect_notes` reads it
# immediately after each `_estimate_count_fused` call. Stateful but
# localized to this module and single-threaded — avoids changing the 5+
# tool callers of `_estimate_count_fused`.
_R23_LAST_AUDIT_FRAME: List[int] = [-1]


def _r23_audit_consume() -> int:
    """Return the most recent audit-promoted frame and clear it."""
    f = _R23_LAST_AUDIT_FRAME[0]
    _R23_LAST_AUDIT_FRAME[0] = -1
    return f
                                                    # (≥3 excludes single-prom edge cases)


def _m16_multiband_peaks(y: np.ndarray, sr: int, min_spacing_frames: int) -> np.ndarray:
    """Union of peaks across librosa's per-mel-band onset envelopes.
    Catches frequency-localized articulations the broadband onset_strength misses."""
    if y.size < M16_STFT_NFFT:
        return np.array([], dtype=int)
    envs = librosa.onset.onset_strength_multi(
        y=y, sr=sr, hop_length=HOP_LENGTH, n_mels=M16_MULTIBAND_MEL_BANDS,
    )
    peaks_union: List[int] = []
    for b in range(envs.shape[0]):
        env_b = envs[b]
        if env_b.size == 0:
            continue
        sm = uniform_filter1d(env_b, size=5)
        prom_thresh = float(M16_PROM_FRAC * (np.max(sm) - np.min(sm)))
        if prom_thresh <= 0:
            continue
        pks, _ = find_peaks(sm, prominence=prom_thresh, distance=min_spacing_frames)
        peaks_union.extend(int(p) for p in pks)
    if not peaks_union:
        return np.array([], dtype=int)
    return np.unique(np.array(peaks_union, dtype=int))


def _m16_spectral_flux_peaks(y: np.ndarray, sr: int, min_spacing_frames: int) -> np.ndarray:
    """Peaks in the positive log-magnitude STFT differential. Broadband
    transient detector — complements multi-band when transients are
    spread across many bands."""
    if y.size < M16_STFT_NFFT:
        return np.array([], dtype=int)
    S = np.abs(librosa.stft(y, n_fft=M16_STFT_NFFT, hop_length=HOP_LENGTH))
    flux = np.maximum(0, np.diff(np.log1p(S), axis=1)).sum(axis=0)
    if flux.size == 0:
        return np.array([], dtype=int)
    flux = uniform_filter1d(flux, size=5)
    prom_thresh = float(M16_PROM_FRAC * (np.max(flux) - np.min(flux)))
    if prom_thresh <= 0:
        return np.array([], dtype=int)
    pks, _ = find_peaks(flux, prominence=prom_thresh, distance=min_spacing_frames)
    return pks.astype(int)


def _m16_baseline_onset_peaks(onset_env: np.ndarray, min_spacing_frames: int) -> np.ndarray:
    """Peaks in the production onset_env at type-A operating prominence —
    used by the saturation check (`onset_peak_count == n_notes`) and by the
    novelty filter when injecting augmented peaks."""
    if onset_env.size == 0:
        return np.array([], dtype=int)
    sm = uniform_filter1d(onset_env, size=5)
    prom_thresh = float(M16_PROM_FRAC * (np.max(sm) - np.min(sm)))
    if prom_thresh <= 0:
        return np.array([], dtype=int)
    pks, _ = find_peaks(sm, prominence=prom_thresh, distance=min_spacing_frames)
    return pks.astype(int)


def _m16_augment_onset_env(
    onset_env: np.ndarray,
    augment_peaks: np.ndarray,
    existing_peaks: np.ndarray,
    tol_frames: int,
) -> Tuple[np.ndarray, np.ndarray]:
    """Add gaussian bumps at NOVEL augment-peak frames (>±tol_frames from
    existing onset peaks). Height = M16_BUMP_HEIGHT_FACTOR × max(onset_env),
    sigma = M16_BUMP_SIGMA_FRAMES.

    Returns (augmented_env, novel_frames). When no novelty exists, returns
    the input env (unchanged) and an empty novel_frames array — callers can
    detect a no-op via `novel_frames.size == 0`."""
    out = onset_env.copy()
    empty = np.array([], dtype=int)
    if augment_peaks.size == 0 or out.size == 0:
        return out, empty
    if existing_peaks.size:
        novel = []
        for p in augment_peaks:
            if np.min(np.abs(existing_peaks - p)) > tol_frames:
                novel.append(int(p))
        novel_arr = np.array(novel, dtype=int)
    else:
        novel_arr = augment_peaks.astype(int)
    if novel_arr.size == 0:
        return out, empty
    env_max = float(np.max(out))
    bump_height = M16_BUMP_HEIGHT_FACTOR * max(env_max, 1e-6)
    radius = 3 * M16_BUMP_SIGMA_FRAMES
    for f in novel_arr:
        for off in range(-radius, radius + 1):
            idx = int(f) + off
            if idx < 0 or idx >= out.size:
                continue
            weight = float(np.exp(-(off ** 2) / (2 * M16_BUMP_SIGMA_FRAMES ** 2)))
            out[idx] = max(out[idx], bump_height * weight)
    return out, novel_arr
