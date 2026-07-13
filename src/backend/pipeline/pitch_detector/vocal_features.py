from typing import List, Optional, Tuple

import librosa
import numpy as np
from scipy.ndimage import uniform_filter1d
from scipy.signal import find_peaks

from .params import (
    CEP_DELTA_WIDTH,
    CEP_FLUX_SMOOTH,
    CEP_MFCC_N,
    CEP_MIN_SPACING_MS,
    CEP_PERCENTILE,
    CEP_RMS_DIP_FRAC,
    VIBRATO_AUTOCORR_MIN,
    VIBRATO_CENTS_MIN,
    VIBRATO_FREQ_HI_HZ,
    VIBRATO_FREQ_LO_HZ,
    VIBRATO_MIN_REGION_MS,
)

# ---------------------------------------------------------------------------
# Vocal-aware features (HPSS, vibrato detection, cepstral re-articulation)
# ---------------------------------------------------------------------------

def _hpss_split(y: np.ndarray) -> Tuple[np.ndarray, np.ndarray]:
    """Split audio into harmonic and percussive components.

    Vocal consonants and re-articulations land in the percussive stream; the
    harmonic stream gives a cleaner f0 contour for pitch tracking. Aggressive
    percussive margin so brief consonant transients aren't smeared back into
    the harmonic stream.
    """
    if y.size < 2048:
        return y.copy(), np.zeros_like(y)
    y_harm, y_perc = librosa.effects.hpss(y, margin=(1.0, 3.0))
    return y_harm.astype(y.dtype), y_perc.astype(y.dtype)


def _detect_vibrato_regions(
    f0: np.ndarray,
    voiced: np.ndarray,
    sr: int,
    hop_length: int,
) -> List[Tuple[int, int]]:
    """Return [(start_frame, end_frame), ...] of sustained vibrato regions.

    For each voiced region >= VIBRATO_MIN_REGION_MS, computes cents around the
    nearest-semitone median and inspects the autocorrelation of the residual
    in the vocal-vibrato band (4.5-8 Hz). Regions with BOTH a strong periodic
    component (autocorr >= VIBRATO_AUTOCORR_MIN) AND non-trivial cents
    amplitude (>= VIBRATO_CENTS_MIN peak-to-peak) are flagged. Heuristic,
    no training data.
    """
    if f0.size == 0:
        return []
    fps = float(sr) / float(hop_length)
    min_frames = int(VIBRATO_MIN_REGION_MS * fps / 1000.0)
    lag_min = max(2, int(round(fps / VIBRATO_FREQ_HI_HZ)))
    lag_max = max(lag_min + 1, int(round(fps / VIBRATO_FREQ_LO_HZ)))
    regions: List[Tuple[int, int]] = []
    n = f0.size
    i = 0
    while i < n:
        while i < n and not voiced[i]:
            i += 1
        if i >= n:
            break
        j = i
        while j < n and voiced[j]:
            j += 1
        if j - i >= min_frames:
            # Inside a voiced region all f0 values are > 0 and finite. Use the
            # raw segment directly — filtering by `isfinite` would compress the
            # array and destroy the time structure that autocorrelation needs.
            seg_f0 = f0[i:j]
            seg_midi = 12.0 * np.log2(seg_f0 / 440.0) + 69.0
            center = float(np.round(np.median(seg_midi)))
            residual = 100.0 * (seg_midi - center)
            res0 = residual - residual.mean()
            if res0.size > lag_max:
                ac = np.correlate(res0, res0, mode="full")[res0.size - 1:]
                ac0 = ac[0] if ac.size else 0.0
                if ac0 > 1e-9:
                    ac = ac / ac0
                    band = ac[lag_min:lag_max + 1]
                    if (
                        band.size
                        and float(band.max()) >= VIBRATO_AUTOCORR_MIN
                        and float(residual.max() - residual.min()) >= VIBRATO_CENTS_MIN
                    ):
                        regions.append((i, j))
        i = j
    return regions


def _suppress_onsets_in_regions(
    peaks: np.ndarray,
    regions: List[Tuple[int, int]],
    env: np.ndarray,
) -> np.ndarray:
    """Inside each vibrato region, keep only the highest-prominence peak.

    Peaks outside every region pass through unchanged. The kept peak in a
    region represents the note's true onset; the rest are vibrato cycles.
    """
    if not regions or peaks.size == 0:
        return peaks
    kept: List[int] = []
    used: set = set()
    for p in peaks:
        p_int = int(p)
        in_idx: Optional[int] = None
        for idx, (a, b) in enumerate(regions):
            if a <= p_int < b:
                in_idx = idx
                break
        if in_idx is None:
            kept.append(p_int)
            continue
        if in_idx in used:
            continue
        a, b = regions[in_idx]
        in_region = peaks[(peaks >= a) & (peaks < b)]
        if in_region.size == 0:
            continue
        in_region_idx = np.minimum(in_region, env.size - 1)
        top = int(in_region[int(np.argmax(env[in_region_idx]))])
        kept.append(top)
        used.add(in_idx)
    return np.array(sorted(set(kept)), dtype=int)


def _cepstral_rearticulation_onsets(
    y: np.ndarray,
    sr: int,
    hop_length: int,
    rms: np.ndarray,
) -> np.ndarray:
    """Find candidate re-articulation onsets from MFCC delta peaks.

    Vowel changes (formant shifts) at constant pitch don't always produce
    onset-envelope peaks, but they do show up as sharp MFCC transitions.
    Catches re-articulations that the onset_strength detector misses.

    Runs on the loudness-normalized full-spectrum audio (NOT the percussive
    stream — HPSS strips formants). Returns frame indices at `hop_length`
    resolution. Low-energy frames are suppressed via `CEP_RMS_DIP_FRAC` to
    keep hiss / breath from firing the detector.
    """
    if y.size < 2048 or rms.size == 0:
        return np.array([], dtype=int)
    mfcc = librosa.feature.mfcc(y=y, sr=sr, n_mfcc=CEP_MFCC_N, hop_length=hop_length)
    if mfcc.shape[1] < CEP_DELTA_WIDTH:
        return np.array([], dtype=int)
    dmfcc = librosa.feature.delta(mfcc, width=CEP_DELTA_WIDTH)
    flux = np.linalg.norm(dmfcc, axis=0)
    flux = uniform_filter1d(flux, size=CEP_FLUX_SMOOTH)
    if flux.size == 0:
        return np.array([], dtype=int)
    thresh = float(np.percentile(flux, CEP_PERCENTILE)) + float(np.std(flux))
    distance = max(1, int(round(CEP_MIN_SPACING_MS / 1000.0 * sr / hop_length)))
    peaks, _ = find_peaks(flux, distance=distance, height=thresh)
    if peaks.size == 0:
        return peaks.astype(int)
    rms_thresh = float(np.median(rms)) * CEP_RMS_DIP_FRAC
    safe_idx = np.minimum(peaks, rms.size - 1)
    keep = rms[safe_idx] > rms_thresh
    return peaks[keep].astype(int)
