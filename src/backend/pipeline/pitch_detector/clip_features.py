from typing import List, Tuple
from dataclasses import dataclass

import numpy as np
from scipy.ndimage import uniform_filter1d
from scipy.signal import find_peaks

from .params import (
    COARSE_GAP_MIN_FRAMES,
    FRAME_DURATION,
    HOP_LENGTH,
    HPSS_PERC_ENERGY_MIN,
    LEAP_CENTS_THRESHOLD,
    MELODIC_MOTION_MIN_HZ,
    MIN_NOTE_SPACING_MS,
    ONSET_FILT_LOOKBACK_MS,
    ONSET_FILT_WINDOW_MS,
    PITCH_MEDFILT_MS,
    PROBE_PROM,
    PROBE_SMOOTH,
    STEP_CENTS_MIN,
    SYLLABLE_RATE_FAST_HZ,
    SYLLABLE_RATE_SUSTAINED_HZ,
    VIB_DOMINANT_FRAC,
    VOICED_GAP_MIN_FRAMES,
    VOICED_RATIO_SUSTAINED,
    VOICED_RUN_LONG_MS,
    VOICED_RUN_SHORT_MS,
)
from .count_ensemble import _medfilt_per_voiced_region
from .vocal_features import _hpss_split

@dataclass
class ClipFeatures:
    voiced_ratio: float
    voiced_duration_s: float
    voiced_segment_count: int            # gap ≥ 30 ms — fine-grained
    coarse_voiced_segment_count: int     # gap ≥ 100 ms — separately-articulated phrases
    mean_voiced_run_ms: float
    f0_cents_jitter_typical: float       # median of positive sub-leap |Δcents| on voiced-continuous pairs
    vibrato_total_ms: float
    vibrato_region_count: int
    hpss_perc_frac: float
    interpeak_spacing_ms_p25: float
    interpeak_spacing_ms_p50: float
    interpeak_spacing_ms_p75: float
    pitch_range_semitones: float
    leap_rate_hz: float                  # leaps (≥ minor-third) per voiced second
    step_rate_hz: float                  # melodic steps (quarter-tone ≤ Δ < minor-third) per voiced second
    syllable_rate_hz: float
    # Cached intermediates for downstream callers (Day 2+):
    midi_smooth: np.ndarray
    window_frames: int
    lookback_frames: int


def _extract_clip_features(
    y: np.ndarray,
    sr: int,
    onset_env: np.ndarray,
    rms: np.ndarray,
    f0: np.ndarray,
    voiced: np.ndarray,
    vibrato_regions: List[Tuple[int, int]],
    hop_length: int = HOP_LENGTH,
) -> ClipFeatures:
    """Compute the per-clip acoustic fingerprint used by the type classifier.

    All quantities derive from signals already computed in detect_notes;
    nothing is fit on data. Time-based features convert frames -> ms via the
    existing FRAME_DURATION constant. The probe sweep at (PROBE_SMOOTH,
    PROBE_PROM) gives a coarse onset-density estimate before the type-aware
    operating region is picked.
    """
    voiced_ratio = float(np.mean(voiced)) if voiced.size else 0.0
    voiced_duration_s = float(voiced.sum()) * FRAME_DURATION

    run_lens: List[int] = []
    seg_count = 0
    n = voiced.size
    i = 0
    last_voiced_end = -10_000
    while i < n:
        while i < n and not voiced[i]:
            i += 1
        if i >= n:
            break
        j = i
        while j < n and voiced[j]:
            j += 1
        run_lens.append(j - i)
        if i - last_voiced_end >= VOICED_GAP_MIN_FRAMES:
            seg_count += 1
        last_voiced_end = j
        i = j
    mean_voiced_run_ms = (
        float(np.mean(run_lens)) * FRAME_DURATION * 1000.0 if run_lens else 0.0
    )

    # Coarse voiced-segment count: voiced phrases separated by gaps ≥ 100 ms
    # (typical consonant/breath break between separately-articulated notes).
    # For sustained singing this approximates note count directly. For
    # moderate-tempo articulated singing it also tracks per-note voicing
    # structure better than the fine-grained voiced_segment_count which
    # over-counts spurious 30-ms gaps inside one note.
    coarse_seg_count = 0
    in_seg = False
    gap_len = 0
    for v in voiced:
        if v:
            if not in_seg:
                coarse_seg_count += 1
                in_seg = True
            gap_len = 0
        else:
            if in_seg:
                gap_len += 1
                if gap_len >= COARSE_GAP_MIN_FRAMES:
                    in_seg = False
                    gap_len = 0

    # Intra-segment jitter floor: |Δcents| between voiced-continuous frame
    # pairs, filtered to sub-leap and positive. Captures pYIN-quantized
    # pitch wobble within a single note. (Mostly pYIN bin noise on tight
    # vocals — informational, not load-bearing for the type classifier.)
    f0_cents_jitter_typical = 0.0
    if voiced.any():
        f0v = np.where(voiced, f0, np.nan)
        with np.errstate(invalid="ignore", divide="ignore"):
            cents = 1200.0 * np.log2(f0v / 440.0)
        dc = np.diff(cents)
        dc = dc[np.isfinite(dc)]
        if dc.size:
            adc = np.abs(dc)
            sub_leap = adc[(adc > 0) & (adc < LEAP_CENTS_THRESHOLD)]
            if sub_leap.size:
                f0_cents_jitter_typical = float(np.median(sub_leap))

    # Melodic motion: take the median MIDI of each voiced segment, then
    # measure |Δmidi| between consecutive segments. This is the music-theory
    # definition of melodic motion — "from one note's pitch to the next's"
    # — and correctly handles the (common vocal) case where consecutive
    # notes are separated by a consonant or breath unvoiced frame.
    seg_medians: List[float] = []
    if voiced.any():
        i = 0
        nv = voiced.size
        while i < nv:
            while i < nv and not voiced[i]:
                i += 1
            if i >= nv:
                break
            j = i
            while j < nv and voiced[j]:
                j += 1
            seg_f0 = f0[i:j]
            seg_f0 = seg_f0[np.isfinite(seg_f0) & (seg_f0 > 0)]
            if seg_f0.size:
                seg_midi = 12.0 * np.log2(seg_f0 / 440.0) + 69.0
                seg_medians.append(float(np.median(seg_midi)))
            i = j

    leap_count = 0
    step_count = 0
    if len(seg_medians) >= 2:
        deltas_st = np.abs(np.diff(np.asarray(seg_medians)))
        leap_count = int(np.sum(deltas_st >= LEAP_CENTS_THRESHOLD / 100.0))
        step_count = int(
            np.sum(
                (deltas_st >= STEP_CENTS_MIN / 100.0)
                & (deltas_st < LEAP_CENTS_THRESHOLD / 100.0)
            )
        )
    leap_rate_hz = float(leap_count) / max(1e-3, voiced_duration_s)
    step_rate_hz = float(step_count) / max(1e-3, voiced_duration_s)

    vib_frames = sum((b - a) for a, b in vibrato_regions)
    vibrato_total_ms = float(vib_frames) * FRAME_DURATION * 1000.0
    vibrato_region_count = len(vibrato_regions)

    try:
        _, y_perc = _hpss_split(y)
        total_e = float(np.mean(y * y)) + 1e-12
        perc_e = float(np.mean(y_perc * y_perc))
        hpss_perc_frac = perc_e / total_e
    except Exception:
        hpss_perc_frac = 0.0

    if onset_env.size:
        env = uniform_filter1d(onset_env, size=PROBE_SMOOTH)
        span = float(env.max() - env.min())
        min_spacing = max(1, int(round(MIN_NOTE_SPACING_MS / 1000.0 / FRAME_DURATION)))
        if span > 1e-9:
            probe_peaks, _ = find_peaks(
                env, distance=min_spacing, prominence=span * PROBE_PROM
            )
        else:
            probe_peaks = np.array([], dtype=int)
    else:
        probe_peaks = np.array([], dtype=int)

    if probe_peaks.size >= 2:
        diffs_ms = np.diff(probe_peaks) * FRAME_DURATION * 1000.0
        p25 = float(np.percentile(diffs_ms, 25))
        p50 = float(np.percentile(diffs_ms, 50))
        p75 = float(np.percentile(diffs_ms, 75))
    else:
        p25 = p50 = p75 = 0.0

    syllable_rate_hz = (
        float(probe_peaks.size) / max(1e-3, voiced_duration_s)
        if voiced_duration_s > 0 else 0.0
    )

    pitch_range_semitones = 0.0
    if voiced.any():
        f0v = f0[voiced]
        f0v = f0v[np.isfinite(f0v) & (f0v > 0)]
        if f0v.size >= 2:
            midi = 12.0 * np.log2(f0v / 440.0) + 69.0
            pitch_range_semitones = float(
                np.percentile(midi, 95) - np.percentile(midi, 5)
            )

    safe_f0 = np.where((f0 > 0) & np.isfinite(f0), f0, 1.0)
    midi_smooth_pre = np.where(
        voiced & (f0 > 0), 12.0 * np.log2(safe_f0 / 440.0) + 69.0, 0.0
    )
    medfilt_frames = max(1, int(round(PITCH_MEDFILT_MS / 1000.0 / FRAME_DURATION)))
    midi_smooth = _medfilt_per_voiced_region(midi_smooth_pre, voiced, medfilt_frames)
    window_frames = max(1, int(round(ONSET_FILT_WINDOW_MS / 1000.0 / FRAME_DURATION)))
    lookback_frames = max(1, int(round(ONSET_FILT_LOOKBACK_MS / 1000.0 / FRAME_DURATION)))

    return ClipFeatures(
        voiced_ratio=voiced_ratio,
        voiced_duration_s=voiced_duration_s,
        voiced_segment_count=seg_count,
        coarse_voiced_segment_count=coarse_seg_count,
        mean_voiced_run_ms=mean_voiced_run_ms,
        f0_cents_jitter_typical=f0_cents_jitter_typical,
        vibrato_total_ms=vibrato_total_ms,
        vibrato_region_count=vibrato_region_count,
        hpss_perc_frac=hpss_perc_frac,
        interpeak_spacing_ms_p25=p25,
        interpeak_spacing_ms_p50=p50,
        interpeak_spacing_ms_p75=p75,
        pitch_range_semitones=pitch_range_semitones,
        leap_rate_hz=leap_rate_hz,
        step_rate_hz=step_rate_hz,
        syllable_rate_hz=syllable_rate_hz,
        midi_smooth=midi_smooth,
        window_frames=window_frames,
        lookback_frames=lookback_frames,
    )


def _classify_type(feat: ClipFeatures) -> str:
    """Classify a clip into one of {'S','V','F','A','C','M'} from acoustic features.

    All thresholds are principled (vocal physiology / music theory). M is the
    wide-coverage fallback for ambiguous clips.

    Order: V before S; F before A and C; M last.
    """
    is_sustained = (
        feat.voiced_ratio >= VOICED_RATIO_SUSTAINED
        and feat.mean_voiced_run_ms >= VOICED_RUN_LONG_MS
        and feat.syllable_rate_hz <= SYLLABLE_RATE_SUSTAINED_HZ
    )
    vib_frac = (
        (feat.vibrato_total_ms / (feat.voiced_duration_s * 1000.0))
        if feat.voiced_duration_s > 0 else 0.0
    )

    if is_sustained and vib_frac >= VIB_DOMINANT_FRAC:
        return "V"
    if is_sustained:
        return "S"

    is_fast = (
        feat.syllable_rate_hz >= SYLLABLE_RATE_FAST_HZ
        and feat.mean_voiced_run_ms <= VOICED_RUN_SHORT_MS
        and feat.hpss_perc_frac >= HPSS_PERC_ENERGY_MIN
    )
    if is_fast:
        return "F"

    # Melodic-motion character (music theory: disjunct vs conjunct):
    # the distinction is which kind of consecutive interval dominates,
    # NOT total pitch range or syllable rate. A two-octave chromatic
    # scale is still chromatic; a triadic arpeggio across a fifth is
    # still leap-heavy.
    is_leap = (
        feat.leap_rate_hz >= MELODIC_MOTION_MIN_HZ
        and feat.leap_rate_hz >= feat.step_rate_hz
    )
    if is_leap:
        return "A"

    is_chromatic = (
        feat.step_rate_hz >= MELODIC_MOTION_MIN_HZ
        and feat.step_rate_hz > feat.leap_rate_hz
    )
    if is_chromatic:
        return "C"

    return "M"
