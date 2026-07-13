import os
from typing import List, Optional, Tuple

import librosa
import numpy as np
from scipy.ndimage import uniform_filter1d
from scipy.signal import find_peaks

from .params import (
    BUBBLE_MERGE_SAME_PITCH_ST,
    BUBBLE_MIN_DUR_MS,
    BUBBLE_ONSET_LONG_RATIO,
    BUBBLE_ONSET_NOTCH_FRAC,
    BUBBLE_ONSET_PITCH_ST,
    BUBBLE_PEAK_PROM_FRAC,
    BUBBLE_PMOTION_JITTER_K,
    BUBBLE_PMOTION_LONG_RATIO,
    BUBBLE_PMOTION_PROM_FRAC,
    BUBBLE_PMOTION_SLIP_CENTS,
    BUBBLE_PMOTION_STEP_FLOOR_CENTS,
    BUBBLE_RMS_FRAME,
    BUBBLE_SMOOTH_MS,
    BUBBLE_SPLIT_LONG_RATIO,
    BUBBLE_SPLIT_MIN_SHARE,
    BUBBLE_SPLIT_MIN_ST,
    BUBBLE_VALLEY_DEPTH_FRAC,
    BUBBLE_VOCAL_ENERGY_FRAC,
    BUBBLE_VOCAL_VOICED_MIN,
    ENERGYBLOB_FLOOR_MULT,
    ENERGYBLOB_FLOOR_PCTILE,
    FMAX,
    FMIN,
    FRAME_DURATION,
    HOP_LENGTH,
    LEAP_CENTS_THRESHOLD,
    MIN_NOTE_SPACING_MS,
    NoteEvent,
    ONSET_ATTACK_CREST_FRAC,
    ONSET_VOICED_RUN_MS,
    PITCH_MEDFILT_MS,
    RMS_FRAME,
    RMS_HOP,
)
from .contour_energy import _contour_segments_free, _energy_blobs
from .count_ensemble import _medfilt_per_voiced_region
from .segmentation import _strong_onset_frames, _tuner_pitch, _velocity_from_rms
from .vocal_features import _detect_vibrato_regions, _hpss_split

                                  # slip, not a melodic move — zeroed before peak-picking


def _bubble_envelope(y: np.ndarray) -> np.ndarray:
    """Fine-grained amplitude envelope for bubble segmentation (short RMS window)."""
    return librosa.feature.rms(y=y, frame_length=BUBBLE_RMS_FRAME, hop_length=HOP_LENGTH)[0]


def _bubble_segments(env: np.ndarray) -> List[Tuple[int, int]]:
    """Segment the amplitude envelope into note 'bubbles' = [(start, end), ...].

    Each crest of the smoothed envelope is a note; boundaries fall at the valleys
    between crests when the dip is deep enough — true silence OR a relative
    re-attack notch below BUBBLE_VALLEY_DEPTH_FRAC of the lower flanking crest.
    A shallower dip (one note's vibrato/tremolo ripple) is left intact. The noise
    floor and the peak prominence both come from the clip's own RMS spread.
    (A per-clip Otsu-learned depth cutoff was tried and reverted — it under-cut
    fast clips; the relative fixed notch is more robust.)"""
    if env.size == 0:
        return []
    sm = uniform_filter1d(
        env.astype(float),
        size=max(1, int(round(BUBBLE_SMOOTH_MS / 1000.0 / FRAME_DURATION))),
    )
    floor = max(1e-6, float(np.percentile(sm, ENERGYBLOB_FLOOR_PCTILE)) * ENERGYBLOB_FLOOR_MULT)
    dyn = max(1e-9, float(np.percentile(sm, 95)) - floor)
    prom = BUBBLE_PEAK_PROM_FRAC * dyn
    min_dist = max(1, int(round(MIN_NOTE_SPACING_MS / 1000.0 / FRAME_DURATION)))
    peaks, _ = find_peaks(sm, height=floor, prominence=prom, distance=min_dist)
    if peaks.size == 0:
        # No clear crest — fall back to the silence-gated blob spans.
        return _energy_blobs(env)
    n = sm.size
    # Outer edges: walk out from the first/last crest to where energy returns to
    # the noise floor — this IS the silence trim for the leading/trailing notes.
    left = int(peaks[0])
    while left > 0 and sm[left - 1] > floor:
        left -= 1
    right = int(peaks[-1])
    while right < n - 1 and sm[right + 1] > floor:
        right += 1
    right += 1  # exclusive
    bounds = [left]
    for k in range(peaks.size - 1):
        lp, rp = int(peaks[k]), int(peaks[k + 1])
        vidx = lp + int(np.argmin(sm[lp:rp + 1]))
        vval = float(sm[vidx])
        # Cut at a real boundary: silence between the crests, or a relative notch
        # below the lower flanking crest. A shallow dip (vibrato/tremolo ripple)
        # is left intact, so the two crests stay one sustained note.
        if vval <= floor or vval < BUBBLE_VALLEY_DEPTH_FRAC * min(float(sm[lp]), float(sm[rp])):
            bounds.append(vidx)
    bounds.append(right)
    bounds = sorted(set(bounds))
    min_dur = max(1, int(round(BUBBLE_MIN_DUR_MS / 1000.0 / FRAME_DURATION)))
    return [(bounds[i], bounds[i + 1]) for i in range(len(bounds) - 1)
            if bounds[i + 1] - bounds[i] >= min_dur]


def _max_voiced_run(voiced: np.ndarray) -> int:
    """Longest contiguous voiced span (in frames) within `voiced`.

    A high voiced *fraction* can be scattered flicker; a sustained voiced *run*
    is the signature of real phonation. Mirrors the contiguous-run walk used in
    `_pitch_motion_signal`."""
    n = voiced.size
    best = 0
    i = 0
    while i < n:
        while i < n and not voiced[i]:
            i += 1
        j = i
        while j < n and voiced[j]:
            j += 1
        if j - i > best:
            best = j - i
        i = j if j > i else i + 1
    return best


def _trim_onset_to_attack(
    segments: List[Tuple[int, int]], env: np.ndarray, voiced: np.ndarray,
) -> List[Tuple[int, int]]:
    """Fix A — move each bubble's START forward to the true sung attack.

    `_bubble_segments` walks the leading edge down to the noise floor, so an
    inhale/consonant ramp gets pulled into the note. Here we re-anchor the start
    to the first frame inside the bubble that is BOTH:
      - energetic relative to the bubble's OWN crest (env >= frac x crest), and
      - the beginning of a SUSTAINED voiced run (>= ONSET_VOICED_RUN_MS).
    If no such frame exists before the peak (a pure-breath hump with no voiced
    attack), the start is left unchanged — Fix B handles those.

    Subtractive only: the start may only INCREASE, never moves past the bubble's
    peak, and the trimmed bubble is kept >= BUBBLE_MIN_DUR_MS. A note is re-timed,
    never deleted, so this cannot shatter the exact-count clips."""
    if not segments:
        return segments
    min_run = max(1, int(round(ONSET_VOICED_RUN_MS / 1000.0 / FRAME_DURATION)))
    min_dur = max(1, int(round(BUBBLE_MIN_DUR_MS / 1000.0 / FRAME_DURATION)))
    out: List[Tuple[int, int]] = []
    for s, e in segments:
        seg = env[s:e]
        if seg.size == 0:
            out.append((s, e))
            continue
        peak = s + int(np.argmax(seg))
        thr = ONSET_ATTACK_CREST_FRAC * float(seg.max())
        new_s = s
        for f in range(s, peak + 1):
            run_end = min(f + min_run, e)
            if env[f] >= thr and run_end - f >= min_run and bool(voiced[f:run_end].all()):
                new_s = f
                break
        # Safety bounds: never past the peak, only increase, keep >= min duration.
        new_s = min(max(new_s, s), peak)
        if e - new_s < min_dur:
            new_s = max(s, e - min_dur)
        out.append((new_s, e))
    return out


def _reject_nonvocal_bubbles(
    bubbles: List[Tuple[int, int]], voiced: np.ndarray, rms: np.ndarray,
    harm_rms: Optional[np.ndarray] = None, perc_rms: Optional[np.ndarray] = None,
) -> List[Tuple[int, int]]:
    """Drop a bubble only when it is clearly non-vocal — AND quiet relative to
    the clip's own notes. First-principles: a sung note has pitch or real energy;
    a breath / rumble / desk-bump has neither. A bubble reads as non-vocal when
    EITHER:
      - its voiced FRACTION is below BUBBLE_VOCAL_VOICED_MIN (the original cue), OR
      - Fix B: it has NEITHER a sustained voiced RUN (>= ONSET_VOICED_RUN_MS of
        contiguous voiced frames) NOR a harmonic-dominant spectrum (HPSS
        harmonic-RMS >= percussive-RMS). pYIN assigns partial voicing to breath,
        so the fraction cue alone misses it; a breath is broadband (percussive)
        with no sustained run. The harmonic cue is active only when `harm_rms`/
        `perc_rms` are provided.
    Both cues keep the same energy AND-guard, so a loud (possibly soft-attacked)
    real note survives. Per-clip-adaptive — the loudness reference is this clip's
    median bubble energy."""
    if len(bubbles) < 2:
        return bubbles
    energies = np.array([float(np.mean(rms[s:e])) if e > s else 0.0 for s, e in bubbles])
    med_e = float(np.median(energies))
    min_run = max(1, int(round(ONSET_VOICED_RUN_MS / 1000.0 / FRAME_DURATION)))
    out: List[Tuple[int, int]] = []
    for (s, e), en in zip(bubbles, energies):
        vf = float(np.mean(voiced[s:e])) if e > s else 0.0
        quiet = med_e > 0 and en < BUBBLE_VOCAL_ENERGY_FRAC * med_e
        nonvocal_voiced = vf < BUBBLE_VOCAL_VOICED_MIN
        has_run = _max_voiced_run(voiced[s:e]) >= min_run if e > s else False
        if harm_rms is not None and perc_rms is not None and e > s:
            harmonic_dom = float(np.mean(harm_rms[s:e])) >= float(np.mean(perc_rms[s:e]))
        else:
            harmonic_dom = True  # no HPSS streams — disable the harmonic cue
        nonvocal_harm = (not has_run) and (not harmonic_dom)
        if (nonvocal_voiced or nonvocal_harm) and quiet:
            continue  # non-vocal (no pitch / no harmonic tone) AND no real energy
        out.append((s, e))
    return out if out else bubbles


# --- Dual-cue pitch-motion fusion (VTI_BUBBLE_DUAL=1) -----------------------

def _frame_in_regions(frame: int, regions: List[Tuple[int, int]]) -> bool:
    """True if `frame` falls inside any [start, end) region span."""
    for a, b in regions:
        if a <= frame < b:
            return True
    return False


def _clip_cents_jitter(f0: np.ndarray, voiced: np.ndarray) -> float:
    """The clip's own pitch-tracker jitter floor: the median |Δcents| of voiced-
    continuous, sub-leap frame pairs (same definition as
    ClipFeatures.f0_cents_jitter_typical). Used to scale the step threshold so a
    noisy clip auto-raises its bar and a clean clip auto-lowers it — no fixed level."""
    if not voiced.any():
        return 0.0
    f0v = np.where(voiced & (f0 > 0), f0, np.nan)
    with np.errstate(invalid="ignore", divide="ignore"):
        cents = 1200.0 * np.log2(f0v / 440.0)
    dc = np.abs(np.diff(cents))
    dc = dc[np.isfinite(dc)]
    sub = dc[(dc > 0) & (dc < LEAP_CENTS_THRESHOLD)]
    return float(np.median(sub)) if sub.size else 0.0


def _pitch_motion_signal(f0: np.ndarray, voiced: np.ndarray) -> np.ndarray:
    """Per-frame |Δcents/frame| pitch-motion envelope on the RMS frame grid.

    Bright at a SUSTAINED pitch transition (a legato step / leap the amplitude
    envelope has no dip for); ~0 on a held note and across an unvoiced gap. The
    MIDI contour is median-filtered per voiced region first (PITCH_MEDFILT_MS —
    the same de-jitter the contour path uses) so a real step survives but pYIN
    flicker does not, and single-frame octave slips are zeroed. Orthogonal to the
    amplitude cue: this is what lets the fusion recover merged legato notes without
    touching the bubbles amplitude already resolves."""
    n = f0.size
    motion = np.zeros(n, dtype=float)
    if n == 0:
        return motion
    with np.errstate(invalid="ignore", divide="ignore"):
        midi = np.where(voiced & (f0 > 0), 12.0 * np.log2(f0 / 440.0) + 69.0, 0.0)
    mf_win = max(1, int(round(PITCH_MEDFILT_MS / 1000.0 / FRAME_DURATION)))
    midi = _medfilt_per_voiced_region(midi, voiced, mf_win)
    # |Δcents| within each contiguous voiced run only — no motion across a gap.
    i = 0
    while i < n:
        while i < n and not voiced[i]:
            i += 1
        if i >= n:
            break
        j = i
        while j < n and voiced[j]:
            j += 1
        if j - i >= 2:
            dc = np.abs(np.diff(midi[i:j])) * 100.0   # cents per frame
            dc[dc > BUBBLE_PMOTION_SLIP_CENTS] = 0.0   # pYIN octave slip, not a move
            motion[i + 1:j] = dc                       # step lands on the later frame
        i = j
    sm_w = max(1, int(round(BUBBLE_SMOOTH_MS / 1000.0 / FRAME_DURATION)))
    return uniform_filter1d(motion, size=sm_w)


def _pitch_motion_boundaries(motion: np.ndarray) -> np.ndarray:
    """Candidate note-boundary frames = prominent CRESTS of the pitch-motion signal.

    Prominence is a fraction of the clip's OWN motion dynamic range (never a fixed
    cents/frame value); two crests closer than a min note cannot both be boundaries.
    A sustained glissando is a motion PLATEAU (no isolated crest) → no boundary,
    so a smooth slide stays one note; a discrete step is a motion SPIKE → a boundary."""
    if motion.size == 0 or float(np.max(motion)) <= 0.0:
        return np.array([], dtype=int)
    floor = float(np.percentile(motion, ENERGYBLOB_FLOOR_PCTILE))
    dyn = max(1e-9, float(np.percentile(motion, 95)) - floor)
    prom = BUBBLE_PMOTION_PROM_FRAC * dyn
    min_dist = max(1, int(round(MIN_NOTE_SPACING_MS / 1000.0 / FRAME_DURATION)))
    peaks, _ = find_peaks(motion, prominence=prom, distance=min_dist)
    return peaks.astype(int)


def _merge_vibrato_ripple_cuts(
    bubbles: List[Tuple[int, int]], f0: np.ndarray, voiced: np.ndarray,
    vibrato_regions: List[Tuple[int, int]], step_floor_cents: float,
) -> List[Tuple[int, int]]:
    """Undo an amplitude cut that is really a vibrato/tremolo ripple, not a note
    boundary (the over-count fix): merge two adjacent bubbles when their shared
    boundary sits INSIDE a detected vibrato region AND the pitch does NOT step
    across it (the contour returns to the same level). Scoped to vibrato regions
    and gated on no-pitch-step — so, unlike the reverted GLOBAL merge, it never
    fuses a real same-pitch repeat (which lies outside a vibrato region or carries
    a true re-attack the amplitude valley reflects)."""
    if len(bubbles) < 2 or not vibrato_regions:
        return bubbles
    min_dur = max(1, int(round(BUBBLE_MIN_DUR_MS / 1000.0 / FRAME_DURATION)))
    out: List[List[int]] = [list(bubbles[0])]
    for (s, e) in bubbles[1:]:
        ps, _pe = out[-1]
        boundary = s  # bubbles tile contiguously → the shared boundary is s
        if _frame_in_regions(boundary, vibrato_regions):
            p_before = _median_midi(f0, voiced, max(ps, boundary - min_dur), boundary)
            p_after = _median_midi(f0, voiced, boundary, min(e, boundary + min_dur))
            stepped = (p_before is not None and p_after is not None
                       and abs(p_after - p_before) * 100.0 >= step_floor_cents)
            if not stepped:
                out[-1][1] = e  # vibrato ripple — one sustained note, merge
                continue
        out.append([s, e])
    return [(s, e) for s, e in out]


def _fuse_pitch_boundaries(
    bubbles: List[Tuple[int, int]], f0: np.ndarray, voiced: np.ndarray,
    motion_boundaries: np.ndarray, vibrato_regions: List[Tuple[int, int]],
    step_floor_cents: float, med_dur: float,
) -> List[Tuple[int, int]]:
    """Insert qualifying pitch-motion boundaries INTO existing amplitude bubbles —
    recover a legato note the amplitude envelope merged (no dip). ADD-only: a bubble
    with no qualifying interior step is returned unchanged, so resolved bubbles are
    never disturbed. A candidate interior boundary becomes a note boundary iff a
    SINGLE per-clip-adaptive predicate holds: the bubble is longer than the clip's
    median (only a long bubble can hide two notes); the boundary is NOT inside a
    vibrato region (a wobble cycle, not a step); the median pitch a min-note before
    vs after differs by >= the clip's step floor (a real held-to-held interval, not
    a glide); both sub-notes clear the min-note length; and it does not duplicate an
    existing amplitude edge."""
    if not bubbles or motion_boundaries.size == 0 or med_dur <= 0:
        return bubbles
    min_dur = max(1, int(round(BUBBLE_MIN_DUR_MS / 1000.0 / FRAME_DURATION)))
    spacing = max(1, int(round(MIN_NOTE_SPACING_MS / 1000.0 / FRAME_DURATION)))
    long_thr = BUBBLE_PMOTION_LONG_RATIO * med_dur
    out: List[Tuple[int, int]] = []
    for (s, e) in bubbles:
        if (e - s) < long_thr:
            out.append((s, e)); continue  # normal-length bubble — one note
        cands = motion_boundaries[(motion_boundaries > s + min_dur)
                                  & (motion_boundaries < e - min_dur)]
        cuts = [s]
        for b in cands.astype(int):
            if _frame_in_regions(b, vibrato_regions):
                continue  # vibrato cycle, not a note step
            if (b - cuts[-1]) < max(spacing, min_dur) or (e - b) < min_dur:
                continue  # too close to a prior cut / the right edge (dedup)
            p_before = _median_midi(f0, voiced, b - min_dur, b)
            p_after = _median_midi(f0, voiced, b, b + min_dur)
            if p_before is None or p_after is None:
                continue
            if abs(p_after - p_before) * 100.0 < step_floor_cents:
                continue  # not a real sustained pitch step
            cuts.append(b)
        cuts.append(e)
        cuts = sorted(set(cuts))
        for i in range(len(cuts) - 1):
            out.append((cuts[i], cuts[i + 1]))
    return out


def _merge_sustained_dips(
    bubbles: List[Tuple[int, int]], env: np.ndarray, f0: np.ndarray,
    voiced: np.ndarray, strong_frames: np.ndarray,
) -> List[Tuple[int, int]]:
    """Merge two adjacent bubbles that are really ONE sustained note split by a
    tremolo dip — same pitch AND no confident re-attack onset at the boundary
    (a real repeated note re-articulates; a tremolo does not). A boundary that
    reaches true silence is a real note gap and is never merged. The inverse of
    the splitters, and safe because of the same-pitch + no-onset conjunction."""
    if len(bubbles) < 2:
        return bubbles
    sm = uniform_filter1d(
        env.astype(float),
        size=max(1, int(round(BUBBLE_SMOOTH_MS / 1000.0 / FRAME_DURATION))),
    )
    floor = max(1e-6, float(np.percentile(sm, ENERGYBLOB_FLOOR_PCTILE)) * ENERGYBLOB_FLOOR_MULT)
    guard = max(1, int(round(0.5 * BUBBLE_MIN_DUR_MS / 1000.0 / FRAME_DURATION)))
    out: List[List[int]] = [list(bubbles[0])]
    for s, e in bubbles[1:]:
        ps, pe = out[-1]
        boundary = s  # bubbles tile contiguously, so the shared boundary is s == pe
        lo, hi = max(0, boundary - 1), min(sm.size, boundary + 2)
        is_silence = float(np.min(sm[lo:hi])) <= floor if hi > lo else True
        p_prev = _median_midi(f0, voiced, ps, pe)
        p_cur = _median_midi(f0, voiced, s, e)
        same_pitch = (p_prev is not None and p_cur is not None
                      and abs(p_prev - p_cur) <= BUBBLE_MERGE_SAME_PITCH_ST)
        onset_here = bool(strong_frames.size) and bool(
            np.any(np.abs(strong_frames - boundary) <= guard))
        if (not is_silence) and same_pitch and not onset_here:
            out[-1][1] = e  # one sustained note with a tremolo dip — merge
        else:
            out.append([s, e])
    return [(s, e) for s, e in out]


def _median_midi(f0: np.ndarray, voiced: np.ndarray, a: int, b: int) -> Optional[float]:
    """Median MIDI pitch of the voiced frames in [a, b), or None if unvoiced."""
    a = max(0, a); b = min(len(f0), b)
    if b <= a:
        return None
    seg = f0[a:b]; vv = voiced[a:b]
    vals = seg[vv & (seg > 0) & np.isfinite(seg)]
    if vals.size == 0:
        return None
    return float(12.0 * np.log2(float(np.median(vals)) / 440.0) + 69.0)


def _split_bubble_by_onset(
    s: int, e: int, strong_frames: np.ndarray, env: np.ndarray,
    f0: np.ndarray, voiced: np.ndarray, long_thr_frames: int = 0,
) -> List[Tuple[int, int]]:
    """Split a bubble at internal RE-ARTICULATION onsets: confident attack frames
    (librosa's local-adaptive picker) that fall INSIDE the bubble AND are
    corroborated by either a DEEP re-attack energy notch or a SUSTAINED pitch
    step. Only an unusually LONG bubble (vs the clip median) is a candidate — a
    normal-length bubble with an internal onset is one note plus vibrato ripple.
    Recovers same-pitch repeats and legato notes that share one energy hump while
    staying vibrato-safe. Returns sub-segments tiling [s, e)."""
    min_dur = max(1, int(round(BUBBLE_MIN_DUR_MS / 1000.0 / FRAME_DURATION)))
    if (e - s) < max(2 * min_dur, long_thr_frames) or strong_frames.size == 0:
        return [(s, e)]
    inside = strong_frames[(strong_frames > s + min_dur) & (strong_frames < e - min_dur)]
    cuts = [s]
    for fr in inside.astype(int):
        if fr - cuts[-1] < min_dur:
            continue
        # Re-attack notch: the envelope dips below the prior crest just before the
        # onset, then rises into it (energy fell then re-attacked).
        pre0 = max(cuts[-1], fr - min_dur)
        prior_crest = float(np.max(env[cuts[-1]:fr + 1])) if fr > cuts[-1] else 0.0
        local_min = float(np.min(env[pre0:fr + 1])) if fr > pre0 else prior_crest
        notch = prior_crest > 0 and local_min <= BUBBLE_ONSET_NOTCH_FRAC * prior_crest
        # Held-pitch step across the onset (a legato move to a new note).
        lo = _median_midi(f0, voiced, fr - min_dur, fr)
        hi = _median_midi(f0, voiced, fr, fr + min_dur)
        pstep = lo is not None and hi is not None and abs(hi - lo) >= BUBBLE_ONSET_PITCH_ST
        if notch or pstep:
            cuts.append(fr)
    if len(cuts) == 1:
        return [(s, e)]
    cuts.append(e)
    return [(cuts[i], cuts[i + 1]) for i in range(len(cuts) - 1)]


def _split_bubble_by_pitch(
    s: int, e: int, f0: np.ndarray, voiced: np.ndarray, rms: np.ndarray,
    long_thr_frames: int = 0,
) -> List[Tuple[int, int]]:
    """Split one bubble into >1 note ONLY when its pitch contour holds >= 2
    distinct, sustained pitch levels a real interval apart — the legato case the
    user flagged ('one bubble that should really be two'). Robust against
    vibrato: a pitch level that RECURS (A-B-A...) is oscillation around a centre,
    not a melodic move, so it is left whole; and each sub-note must occupy a real
    share of the bubble. Returns sub-segments tiling [s, e); [(s, e)] when there
    is no confident split."""
    if (e - s) < long_thr_frames:
        return [(s, e)]  # short bubble — unambiguously one note
    seg = _contour_segments_free(f0[s:e], voiced[s:e], rms[s:e])  # frames relative to s
    if len(seg) < 2:
        return [(s, e)]
    # Merge neighbours closer than a real interval — wobble, not a new note.
    merged: List[List[int]] = [list(seg[0])]
    for ss, ee, p in seg[1:]:
        if abs(p - merged[-1][2]) < BUBBLE_SPLIT_MIN_ST:
            merged[-1][1] = ee
        else:
            merged.append([ss, ee, p])
    if len(merged) < 2:
        return [(s, e)]
    # Vibrato guard: a recurring pitch level means the contour oscillates around a
    # centre (vibrato / trill ripple) rather than stepping through a melody — one
    # note, not legato.
    levels = [p for _, _, p in merged]
    if len(set(levels)) < len(levels):
        return [(s, e)]
    # Each sub-note must be a real note: >= the min-note floor AND a real share of
    # the bubble (so a brief pitch overshoot at a boundary doesn't spawn a note).
    min_dur = max(1, int(round(BUBBLE_MIN_DUR_MS / 1000.0 / FRAME_DURATION)))
    share = max(min_dur, int(round(BUBBLE_SPLIT_MIN_SHARE * (e - s))))
    if any((ee - ss) < share for ss, ee, _ in merged):
        return [(s, e)]
    # Boundaries at the midpoint of each inter-plateau gap; tile [s, e).
    bounds = [s]
    for i in range(len(merged) - 1):
        bounds.append(s + (merged[i][1] + merged[i + 1][0]) // 2)
    bounds.append(e)
    return [(bounds[i], bounds[i + 1]) for i in range(len(bounds) - 1)]


def _detect_notes_bubble_first(
    y: np.ndarray,
    sr: int,
    onset_env: np.ndarray,
    rms: np.ndarray,
    total_frames: int,
    fast_pitch: bool = False,
) -> List[NoteEvent]:
    """Pure envelope-first detector (VTI_BUBBLE_FIRST=1). The energy bubbles decide
    the count AND the placement; a conservative pitch-plateau split recovers legato
    runs. No count ensemble, no phantom cascade — the count emerges from the clip.

    fast_pitch=True reads each note's pitch from the full-clip pYIN contour instead of
    a fresh per-segment pyin (much faster; used by the note editor's detect_only). The
    segmentation/count is identical either way."""
    rms = rms[:total_frames]
    if rms.size == 0:
        return []

    # Full-clip pitch contour, computed once. This f0 drives the VOICED MASK used by
    # segmentation (onset-trim + non-vocal rejection) — NOT the reported note pitch,
    # which is read precisely per segment by _tuner_pitch below. fast_pitch therefore
    # runs this contour at a coarser pYIN resolution (0.25 vs 0.1 semitone, ~10x faster):
    # the voiced mask is unchanged by resolution, so the note COUNT is identical, while
    # the per-segment _tuner_pitch keeps every note's PITCH bit-for-bit. Used by the note
    # editor's detect_only to cut the dominant cost without changing the result.
    try:
        f0, _vf, _vp = librosa.pyin(
            y, fmin=FMIN, fmax=FMAX, sr=sr,
            frame_length=2048, hop_length=HOP_LENGTH, fill_na=0.0,
            resolution=(0.25 if fast_pitch else 0.1),
        )
    except Exception:  # noqa: BLE001 — pyin should not hard-fail the detector
        f0 = None
    if f0 is None or f0.size == 0:
        f0 = np.zeros(total_frames, dtype=float)
    if f0.size >= total_frames:
        f0 = f0[:total_frames]
    else:
        f0 = np.concatenate([f0, np.zeros(total_frames - f0.size, dtype=float)])
    voiced = (f0 > 0) & np.isfinite(f0)

    p95_rms = float(np.percentile(rms, 95)) if rms.size else 0.0

    env = _bubble_envelope(y)[:total_frames]
    bubbles = _bubble_segments(env)
    if not bubbles:
        return []

    # Fix A (default on; set VTI_BUBBLE_ONSET_TRIM=0 to disable) — re-time each onset forward to
    # the sung attack before the non-vocal rejection, so the surviving bubbles read cleaner for Fix B.
    if os.environ.get("VTI_BUBBLE_ONSET_TRIM", "1") != "0":
        bubbles = _trim_onset_to_attack(bubbles, env, voiced)

    # Fix B (DEFAULT ON; set VTI_BUBBLE_BREATH_REJECT=0 to disable) — HPSS
    # harmonic/percussive RMS streams let the non-vocal rejection see breath that
    # pYIN partially voiced. Computed once per clip; the HPSS cost is paid only on
    # this default-on path (skipped when the flag is 0).
    harm_rms = perc_rms = None
    if os.environ.get("VTI_BUBBLE_BREATH_REJECT", "1") != "0":
        hy, py_ = _hpss_split(y)
        harm_rms = librosa.feature.rms(y=hy, frame_length=RMS_FRAME, hop_length=RMS_HOP)[0][:total_frames]
        perc_rms = librosa.feature.rms(y=py_, frame_length=RMS_FRAME, hop_length=RMS_HOP)[0][:total_frames]

    # Stage: drop clearly non-vocal humps (breath / rumble) — over-count guard.
    bubbles = _reject_nonvocal_bubbles(bubbles, voiced, rms, harm_rms, perc_rms)
    if not bubbles:
        return []

    # DEFAULT = pure bubbles + non-vocal rejection: the stable core. Three within-segment
    # refinements exist but are OFF by default (each helps a few clips as a global rule but
    # regresses more), opt-in for future per-clip-gated work:
    #   VTI_BUBBLE_MERGE=1        — re-merge a tremolo-split sustained note
    #   VTI_BUBBLE_ONSET_SPLIT=1  — split at a confirmed internal re-attack onset
    #   VTI_BUBBLE_SPLIT=1        — split at a sustained pitch-plateau change
    segments: List[Tuple[int, int]] = list(bubbles)
    if os.environ.get("VTI_BUBBLE_DUAL") == "1":
        # Dual-cue pitch-motion fusion (opt-in, off by default): one adaptive decision that ADDS
        # interior cuts where the pitch steps but amplitude does not (recover legato under-counts)
        # and REMOVES amplitude cuts that are vibrato ripples (reject over-counts). Staged via
        # VTI_BUBBLE_DUAL_STAGE:
        #   "A"   = pitch split + gates, no vibrato handling
        #   "AB"  = + vibrato suppression of pitch boundaries
        #   "ABC" = + vibrato-ripple amplitude merge (default)
        #   "M"   = merge only (no split)
        # Off by default because on real singing the pitch-step-vs-amplitude orthogonality it
        # assumes doesn't hold: continuous portamento makes |Δcents/dt| crest everywhere, so the
        # split over-fires, and same-pitch re-articulations are invisible to a pitch cue.
        stage = os.environ.get("VTI_BUBBLE_DUAL_STAGE", "ABC").upper()
        vibrato_regions = _detect_vibrato_regions(f0, voiced, sr, HOP_LENGTH)
        step_floor = max(
            BUBBLE_PMOTION_STEP_FLOOR_CENTS,
            BUBBLE_PMOTION_JITTER_K * _clip_cents_jitter(f0, voiced),
        )
        if "C" in stage or "M" in stage:  # §B.2 — merge first (median for §C is post-merge)
            bubbles = _merge_vibrato_ripple_cuts(bubbles, f0, voiced, vibrato_regions, step_floor)
        segments = list(bubbles)
        if "A" in stage:  # §A+§C pitch-step split (off for merge-only "M")
            med_dur = float(np.median([e - s for s, e in bubbles])) if bubbles else 0.0
            motion = _pitch_motion_signal(f0, voiced)
            mb = _pitch_motion_boundaries(motion)
            split_regions = vibrato_regions if ("B" in stage) else []  # §B.1 suppression
            segments = _fuse_pitch_boundaries(bubbles, f0, voiced, mb, split_regions, step_floor, med_dur)
    elif (os.environ.get("VTI_BUBBLE_MERGE") == "1"
            or os.environ.get("VTI_BUBBLE_ONSET_SPLIT") == "1"
            or os.environ.get("VTI_BUBBLE_SPLIT") == "1"):
        min_spacing_frames = max(1, int(round(MIN_NOTE_SPACING_MS / 1000.0 / FRAME_DURATION)))
        strong_frames = _strong_onset_frames(onset_env, sr, min_spacing_frames)
        if os.environ.get("VTI_BUBBLE_MERGE") == "1":
            bubbles = _merge_sustained_dips(bubbles, env, f0, voiced, strong_frames)
        med_dur = float(np.median([e - s for s, e in bubbles]))
        if os.environ.get("VTI_BUBBLE_ONSET_SPLIT") == "1":
            onset_long_thr = int(round(BUBBLE_ONSET_LONG_RATIO * med_dur))
            segments = [seg for s, e in bubbles
                        for seg in _split_bubble_by_onset(s, e, strong_frames, env, f0, voiced, onset_long_thr)]
        elif os.environ.get("VTI_BUBBLE_SPLIT") == "1":
            long_thr_frames = int(round(BUBBLE_SPLIT_LONG_RATIO * med_dur))
            segments = [seg for s, e in bubbles
                        for seg in _split_bubble_by_pitch(s, e, f0, voiced, rms, long_thr_frames)]
        else:
            segments = list(bubbles)  # merge-only

    notes: List[NoteEvent] = []
    prev_pitch: Optional[int] = None
    for s, e in segments:
        start_time = s * FRAME_DURATION
        end_time = e * FRAME_DURATION
        if end_time <= start_time:
            end_time = start_time + FRAME_DURATION
        # Pitch is always read precisely per-segment (independent of fast_pitch, which
        # only coarsens the voiced-mask contour above) so note pitches never change.
        pitch = _tuner_pitch(y, s, e, sr, prev_pitch)
        seg_rms = float(np.mean(rms[s:e])) if e > s else 0.0
        velocity = _velocity_from_rms(seg_rms, p95_rms)
        notes.append(NoteEvent(start=start_time, end=end_time, pitch=pitch, velocity=velocity))
        prev_pitch = pitch
    notes.sort(key=lambda nt: nt.start)
    return notes
