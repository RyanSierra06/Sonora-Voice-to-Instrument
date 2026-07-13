"""Long-segment note splitting (M5 / M8 / M10) — split a note at a sustained pitch deviation from
its own median."""

from typing import List, Optional, Tuple

import numpy as np

from .params import (
    FRAME_DURATION,
    M10_ABSOLUTE_FLOOR_S,
    M10_LONG_SEG_RATIO,
    M10_MAX_SPLITS_PER_CLIP,
    M10_MIN_RUN_FRAMES,
    M10_SEMITONE_CENTS,
    M10_SIGN_CONSISTENCY,
    M5_LONG_SEG_RATIO,
    M5_MAX_ITERATIONS,
    M5_MIN_RUN_FRAMES,
    M5_QUARTERTONE_CENTS,
    M5_SIGN_CONSISTENCY,
    M5_TYPE_GATE,
    M8_ABSOLUTE_FLOOR_S,
    M8_LONG_SEG_RATIO,
    M8_MAX_ITERATIONS,
    M8_MIN_RUN_FRAMES,
    M8_SEMITONE_CENTS,
    M8_SIGN_CONSISTENCY,
    M8_TYPE_GATE,
    NoteEvent,
)
from .segmentation import _tuner_pitch, _velocity_from_rms


def _longest_sign_consistent_run(deviated: np.ndarray, sign: np.ndarray) -> Tuple[int, int, float]:
    """Return (run_length, run_start_idx, sign_consistency_fraction) for the
    longest contiguous run of True in `deviated`. `sign` is per-frame ±1/0;
    consistency = max(count_pos, count_neg) / run_length within the run."""
    best_len = 0
    best_start = -1
    best_consistency = 0.0
    n = len(deviated)
    i = 0
    while i < n:
        if not deviated[i]:
            i += 1
            continue
        j = i + 1
        while j < n and deviated[j]:
            j += 1
        run_len = j - i
        if run_len > best_len:
            s = sign[i:j]
            pos = int((s > 0).sum())
            neg = int((s < 0).sum())
            best_len = run_len
            best_start = i
            best_consistency = max(pos, neg) / max(run_len, 1)
        i = j
    return best_len, best_start, best_consistency


def _split_long_segments_by_pitch_once(
    notes: List[NoteEvent],
    f0: np.ndarray,
    voiced: np.ndarray,
    y: np.ndarray,
    sr: int,
    rms: np.ndarray,
    p95_rms: float,
    long_ratio: float = M5_LONG_SEG_RATIO,
    cents_threshold: float = M5_QUARTERTONE_CENTS,
    min_run_frames: int = M5_MIN_RUN_FRAMES,
    sign_consistency: float = M5_SIGN_CONSISTENCY,
    absolute_floor_s: float = 0.0,
    max_splits: Optional[int] = None,
) -> List[NoteEvent]:
    """Single-pass implementation of the pitch-stability split.
    Caller is responsible for type-gating and iteration. Thresholds are
    parameterized so type-C (M8) can call the same worker with a tighter
    long-segment ratio, full-semitone deviation, and absolute duration floor.

    If max_splits is set, caps total splits per call to that number and picks
    candidates with the highest ratio-to-clip-median (used by M10 to bound
    iter-2 to a single highest-ratio segment per clip)."""
    if len(notes) < 2:
        return notes
    durs = np.array([n.end - n.start for n in notes], dtype=float)
    median_dur = float(np.median(durs))
    if median_dur <= 0:
        return notes

    # Phase 1 — identify all candidate splits (notes that pass every gate).
    candidates = []  # (orig_idx, s_frame, e_frame, run_start, ratio)
    for i, n in enumerate(notes):
        seg_dur = n.end - n.start
        ratio = seg_dur / median_dur
        if ratio <= long_ratio or seg_dur < absolute_floor_s:
            continue
        s_frame = max(0, int(round(n.start / FRAME_DURATION)))
        e_frame = min(len(f0), int(round(n.end / FRAME_DURATION)))
        if e_frame - s_frame < min_run_frames + 2:
            continue
        seg_f0 = f0[s_frame:e_frame]
        seg_voiced = voiced[s_frame:e_frame]
        valid = seg_voiced & (seg_f0 > 0)
        if valid.sum() < min_run_frames + 2:
            continue

        midi = np.zeros_like(seg_f0)
        midi[valid] = 12.0 * np.log2(seg_f0[valid] / 440.0) + 69.0
        seg_median_midi = float(np.median(midi[valid]))
        dev_cents = (midi - seg_median_midi) * 100.0
        deviated = valid & (np.abs(dev_cents) > cents_threshold)
        sign = np.zeros_like(dev_cents)
        sign[valid] = np.sign(dev_cents[valid])

        run_len, run_start, consistency = _longest_sign_consistent_run(deviated, sign)
        if run_len < min_run_frames or consistency < sign_consistency:
            continue
        candidates.append((i, s_frame, e_frame, run_start, ratio))

    # Phase 2 — optional cap: keep only the top-K by ratio-to-median.
    if max_splits is not None and len(candidates) > max_splits:
        candidates.sort(key=lambda c: (-c[4], c[0]))
        candidates = candidates[:max_splits]

    split_map = {c[0]: c for c in candidates}
    expanded: List[NoteEvent] = []
    for i, n in enumerate(notes):
        if i not in split_map:
            expanded.append(n)
            continue
        _, s_frame, e_frame, run_start, _ = split_map[i]
        split_frame = s_frame + run_start
        split_time = split_frame * FRAME_DURATION
        # Build two sub-segments; recompute pitch + velocity for each.
        first_pitch = _tuner_pitch(y, s_frame, split_frame, sr, n.pitch)
        first_rms = float(np.mean(rms[s_frame:split_frame])) if split_frame > s_frame else 0.0
        first_vel = _velocity_from_rms(first_rms, p95_rms)
        expanded.append(NoteEvent(start=n.start, end=split_time, pitch=first_pitch, velocity=first_vel))

        second_pitch = _tuner_pitch(y, split_frame, e_frame, sr, first_pitch)
        second_rms = float(np.mean(rms[split_frame:e_frame])) if e_frame > split_frame else 0.0
        second_vel = _velocity_from_rms(second_rms, p95_rms)
        expanded.append(NoteEvent(start=split_time, end=n.end, pitch=second_pitch, velocity=second_vel))
    return expanded


def _split_long_segments_by_pitch(
    notes: List[NoteEvent],
    f0: np.ndarray,
    voiced: np.ndarray,
    y: np.ndarray,
    sr: int,
    rms: np.ndarray,
    p95_rms: float,
    ctype: str,
) -> List[NoteEvent]:
    """If a note is longer than 1.6× the clip's median duration AND its f0
    contour holds a sustained quarter-tone+ deviation from the segment
    median for ≥145 ms with ≥80% sign-consistency, split it at the
    deviation onset.

    Iterates to fixed point (bounded by M5_MAX_ITERATIONS): a long
    segment can hide multiple transitions, and each pass splits at one
    boundary, exposing the next. Self-stabilizing because the new
    sub-segments shorten the local median, eventually causing the
    long-segment guard to fail.

    Type-gated to S/V — in sustained-tone context a sustained pitch shift
    inside a note must be a real note transition. Outside S/V, long notes
    legitimately contain pitch slides/bends with identical signatures."""
    if ctype not in M5_TYPE_GATE:
        return notes
    for _ in range(M5_MAX_ITERATIONS):
        new_notes = _split_long_segments_by_pitch_once(
            notes, f0, voiced, y, sr, rms, p95_rms
        )
        if len(new_notes) == len(notes):
            break
        notes = new_notes
    return notes


def _split_long_segments_by_pitch_typec(
    notes: List[NoteEvent],
    f0: np.ndarray,
    voiced: np.ndarray,
    y: np.ndarray,
    sr: int,
    rms: np.ndarray,
    p95_rms: float,
    ctype: str,
) -> List[NoteEvent]:
    """M8 / M10 — type-C variant of the pitch-stability split with tighter
    thresholds.

    M8 (iter-1): splits a note when it is longer than 2.5× the clip median
    AND longer than 1.0 s (absolute), AND its f0 contour holds a sustained
    full-semitone (100¢) deviation from the segment median for ≥145 ms with
    ≥80% sign-consistency.

    M10 (bounded iter-2): after M8 iter-1 fixes its splits, runs one more
    pass with the SAME gates but caps total splits at 1 — choosing the
    surviving segment with the highest ratio-to-current-clip-median. This
    rescues clips that hide a second sustained transition inside an
    abnormally long segment while preventing the compounding overshoot
    that motivates M8_MAX_ITERATIONS=1.

    Type-gated to C — chromatic context allows pitch slides between
    consecutive small-interval notes. The 100¢ deviation threshold (vs
    M5's 50¢) ensures the plateau is a true new note, not a slide passing
    through the quarter-tone boundary. The absolute 1.0 s floor protects
    short long-relative-to-median segments in fast chromatic passages."""
    if ctype not in M8_TYPE_GATE:
        return notes
    for _ in range(M8_MAX_ITERATIONS):
        new_notes = _split_long_segments_by_pitch_once(
            notes, f0, voiced, y, sr, rms, p95_rms,
            long_ratio=M8_LONG_SEG_RATIO,
            cents_threshold=M8_SEMITONE_CENTS,
            min_run_frames=M8_MIN_RUN_FRAMES,
            sign_consistency=M8_SIGN_CONSISTENCY,
            absolute_floor_s=M8_ABSOLUTE_FLOOR_S,
        )
        if len(new_notes) == len(notes):
            break
        notes = new_notes
    # M10 — bounded iter-2: at most 1 split per clip, highest-ratio segment.
    notes = _split_long_segments_by_pitch_once(
        notes, f0, voiced, y, sr, rms, p95_rms,
        long_ratio=M10_LONG_SEG_RATIO,
        cents_threshold=M10_SEMITONE_CENTS,
        min_run_frames=M10_MIN_RUN_FRAMES,
        sign_consistency=M10_SIGN_CONSISTENCY,
        absolute_floor_s=M10_ABSOLUTE_FLOOR_S,
        max_splits=M10_MAX_SPLITS_PER_CLIP,
    )
    return notes
