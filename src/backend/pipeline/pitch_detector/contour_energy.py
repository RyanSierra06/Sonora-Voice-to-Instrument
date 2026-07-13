from typing import List, Optional, Tuple

import numpy as np
from scipy.ndimage import uniform_filter1d
from scipy.signal import medfilt

from .params import (
    ARPRECOV_DESLIP_ST,
    ARPRECOV_LONG_RATIO,
    ARPRECOV_MIN_ABS_S,
    ARPRECOV_MIN_LEAPS,
    ARPRECOV_MIN_LEAP_ST,
    ARPRECOV_MIN_SPAN_ST,
    ARPRECOV_MIN_SUBNOTES,
    ARPRECOV_SUBNOTE_MIN_S,
    CONTOUR_ENERGY_FRAC,
    CONTOUR_FLICKER_MEDFILT,
    CONTOUR_GAP_MS,
    CONTOUR_MIN_NOTE_FLOOR_S,
    ENERGYBLOB_FLOOR_MULT,
    ENERGYBLOB_FLOOR_PCTILE,
    ENERGYBLOB_LOUD_FRAC,
    ENERGYBLOB_MERGE_GAP_MS,
    ENERGYBLOB_MIN_DUR_MS,
    ENERGYBLOB_SMOOTH_MS,
    FRAME_DURATION,
    NoteEvent,
)
from .note_metrics import _per_note_rms_means
from .segmentation import _tuner_pitch, _velocity_from_rms

                                  # finest per-note duration the contour resolves.
                                  # Stage-4 plausibility merges anything shorter
                                  # that isn't onset-confirmed.


def _build_energy_gated_contour(
    f0: np.ndarray, voiced: np.ndarray, rms: np.ndarray,
) -> Optional[Tuple[np.ndarray, np.ndarray, int, int]]:
    """Shared contour construction for the pitch-contour transcribers.

    Returns (sm, qpitch, gap_frames, n):
      - `sm`     — flicker-filtered (median) MIDI contour, NaN where unvoiced.
      - `qpitch` — energy-gated rounded-MIDI contour: NaN where unvoiced OR
        below CONTOUR_ENERGY_FRAC × the clip's voiced-RMS median.
      - `gap_frames` — unvoiced-gap length (frames) that ends a held note.
      - `n`      — common truncation length.
    Returns None when there is too little voiced/energetic material to segment.
    All thresholds are clip-relative (voiced-RMS median); none tuned on the set.
    """
    n = min(len(f0), len(voiced), len(rms))
    if n == 0:
        return None
    f0 = f0[:n]; voiced = voiced[:n]; rms = rms[:n]
    midi = np.full(n, np.nan)
    vi = np.where(voiced & (f0 > 0) & np.isfinite(f0))[0]
    if vi.size < 3:
        return None
    midi[vi] = 12.0 * np.log2(f0[vi] / 440.0) + 69.0
    sm = midi.copy()
    sm[vi] = medfilt(midi[vi].astype(float), CONTOUR_FLICKER_MEDFILT)
    vmed = float(np.median(rms[voiced])) if voiced.any() else float(np.median(rms))
    energetic = rms > CONTOUR_ENERGY_FRAC * vmed
    qpitch = np.where(np.isfinite(sm) & energetic, np.round(sm), np.nan)
    if not np.isfinite(qpitch).any():
        return None
    gap_frames = max(1, int(round(CONTOUR_GAP_MS / 1000.0 / FRAME_DURATION)))
    return sm, qpitch, gap_frames, n


def _contour_segment_at(
    sm: np.ndarray, qpitch: np.ndarray, gap_frames: int, n: int, min_run: int,
) -> List[List[int]]:
    """Segment the energy-gated contour into [start, end, pitch] plateaus at a
    given minimum-run length. Boundaries at >=1-semitone changes; unvoiced gaps
    longer than gap_frames end the note. Runs shorter than min_run fold into the
    previous note; adjacent same-pitch notes then collapse. (Extracted verbatim
    from the former inner `_segments` of `_segment_by_pitch_contour` so both the
    count-anchored bisection and the count-free primary path share one engine.)"""
    raw: List[List[int]] = []
    cs = None; cp = None; grun = 0
    for i in range(n):
        if np.isnan(qpitch[i]):
            if cp is not None:
                grun += 1
                if grun > gap_frames:
                    raw.append([cs, i - grun + 1]); cp = None
            continue
        grun = 0
        if cp is None:
            cs = i; cp = qpitch[i]
        elif abs(qpitch[i] - cp) >= 1:
            raw.append([cs, i]); cs = i; cp = qpitch[i]
        else:
            cp = qpitch[i]
    if cp is not None:
        raw.append([cs, n])
    merged: List[List[int]] = []
    for s, e in raw:
        if (e - s) < min_run and merged:
            merged[-1][1] = e
        else:
            merged.append([s, e])
    out: List[List[int]] = []
    for s, e in merged:
        seg = sm[s:e][np.isfinite(sm[s:e])]
        if seg.size == 0:
            continue
        p = int(round(float(np.median(seg))))
        if out and out[-1][2] == p:
            out[-1][1] = e
        else:
            out.append([s, e, p])
    return out


def _contour_segments_free(
    f0: np.ndarray, voiced: np.ndarray, rms: np.ndarray,
    min_note_s: float = CONTOUR_MIN_NOTE_FLOOR_S,
) -> List[List[int]]:
    """Count-FREE pitch-contour segmentation — the confident-note skeleton for
    the contour-first detector. No n_target bisection, no merge-to-target: the
    plateau count emerges from the clip's own contour at the per-note floor.
    Returns [[start_frame, end_frame, midi_pitch], ...]."""
    built = _build_energy_gated_contour(f0, voiced, rms)
    if built is None:
        return []
    sm, qpitch, gap_frames, n = built
    min_run = max(1, int(round(min_note_s / FRAME_DURATION)))
    return _contour_segment_at(sm, qpitch, gap_frames, n, min_run)


def _recover_arpeggios_in_long_segments(
    notes: List[NoteEvent],
    f0: np.ndarray,
    voiced: np.ndarray,
    y: np.ndarray,
    sr: int,
    rms: np.ndarray,
    p95_rms: float,
    strong_frames: np.ndarray,
) -> List[NoteEvent]:
    """Split a long collapsed leap-run segment into its arpeggio notes via the
    pitch contour. Scoped + leap-gated + onset-gated so it touches nothing but
    real arpeggios (sustained/drifting held notes have no internal attacks)."""
    if len(notes) < 1:
        return notes
    durs = np.array([n.end - n.start for n in notes], dtype=float)
    med = float(np.median(durs)) if durs.size else 0.0
    if med <= 0:
        return notes
    long_thr = max(ARPRECOV_MIN_ABS_S, ARPRECOV_LONG_RATIO * med)
    out: List[NoteEvent] = []
    for nt in notes:
        if (nt.end - nt.start) < long_thr:
            out.append(nt); continue
        s_f = max(0, int(round(nt.start / FRAME_DURATION)))
        e_f = min(len(f0), len(voiced), len(rms), int(round(nt.end / FRAME_DURATION)))
        if e_f - s_f < 4:
            out.append(nt); continue
        sub = _contour_segments_free(f0[s_f:e_f], voiced[s_f:e_f], rms[s_f:e_f],
                                     min_note_s=ARPRECOV_SUBNOTE_MIN_S)
        sub = [(ss, ee, pp) for (ss, ee, pp) in sub
               if (ee - ss) * FRAME_DURATION >= ARPRECOV_SUBNOTE_MIN_S]
        if len(sub) < ARPRECOV_MIN_SUBNOTES:
            out.append(nt); continue
        # De-slip: a sub-note far BELOW the segment's stable pitch is a pYIN
        # sub-harmonic error, not a sung note — pull it up so it neither inflates
        # the span/leap gate nor gets emitted as a wild low octave.
        floor_pitch = nt.pitch - ARPRECOV_DESLIP_ST
        sub = [(ss, ee, (pp if pp >= floor_pitch else nt.pitch)) for (ss, ee, pp) in sub]
        pitches = [pp for _, _, pp in sub]
        span = max(pitches) - min(pitches)
        n_leaps = sum(1 for k in range(len(pitches) - 1)
                      if abs(pitches[k + 1] - pitches[k]) >= ARPRECOV_MIN_LEAP_ST)
        # Real collapsed arpeggio: a wide-span, leap-heavy run. A sustained note
        # (1 pitch), a trill/drift (narrow span), and a stepwise run (few leaps)
        # each fail a gate and stay one note.
        if span < ARPRECOV_MIN_SPAN_ST or n_leaps < ARPRECOV_MIN_LEAPS:
            out.append(nt); continue
        prev_pitch: Optional[int] = None
        for (ss, ee, _pp) in sub:
            a = s_f + int(ss); b = s_f + int(ee)
            pitch = _tuner_pitch(y, a, b, sr, prev_pitch)
            if pitch < floor_pitch:          # de-slip the emitted pitch too
                pitch = nt.pitch
            seg_rms = float(np.mean(rms[a:b])) if b > a else 0.0
            out.append(NoteEvent(start=a * FRAME_DURATION, end=b * FRAME_DURATION,
                                 pitch=pitch, velocity=_velocity_from_rms(seg_rms, p95_rms)))
            prev_pitch = pitch
    return out
                                  # median detected-note energy — a real note, not a faint
                                  # breath / amplitude ripple between notes


def _energy_blobs(rms: np.ndarray) -> List[Tuple[int, int]]:
    """Return [(start_frame, end_frame), ...] for each sustained energy blob — a
    contiguous span where the smoothed RMS envelope sits above the clip's noise
    floor. Per-clip-adaptive (floor from the clip's own RMS distribution)."""
    if rms.size == 0:
        return []
    sm = uniform_filter1d(rms.astype(float), size=max(1, int(round(ENERGYBLOB_SMOOTH_MS / 1000.0 / FRAME_DURATION))))
    floor = max(1e-6, float(np.percentile(sm, ENERGYBLOB_FLOOR_PCTILE)) * ENERGYBLOB_FLOOR_MULT)
    active = sm > floor
    spans: List[List[int]] = []
    i, n = 0, len(active)
    while i < n:
        if not active[i]:
            i += 1; continue
        j = i
        while j < n and active[j]:
            j += 1
        spans.append([i, j]); i = j
    merge_g = max(1, int(round(ENERGYBLOB_MERGE_GAP_MS / 1000.0 / FRAME_DURATION)))
    merged: List[List[int]] = []
    for s, e in spans:
        if merged and s - merged[-1][1] <= merge_g:
            merged[-1][1] = e
        else:
            merged.append([s, e])
    min_d = max(1, int(round(ENERGYBLOB_MIN_DUR_MS / 1000.0 / FRAME_DURATION)))
    return [(s, e) for s, e in merged if e - s >= min_d]


def _recover_missed_energy_blobs(
    notes: List[NoteEvent],
    rms: np.ndarray,
    y: np.ndarray,
    sr: int,
    p95_rms: float,
) -> List[NoteEvent]:
    """Add a note for every energy blob that no detected note overlaps — the
    'every blob is a note' guarantee. Additive: blobs already covered are left
    alone, so correctly-detected clips are unchanged."""
    blobs = _energy_blobs(rms)
    if not blobs:
        return notes
    # Loud reference: the clip's median detected-note energy. Only recover blobs
    # that are at least ENERGYBLOB_LOUD_FRAC of it — i.e. as loud as a real note,
    # not a faint breath/ripple that happens to clear the noise floor.
    note_rms = [r for r in _per_note_rms_means(notes, rms) if not np.isnan(r)]
    med_note_rms = float(np.median(note_rms)) if note_rms else 0.0
    out = list(notes)
    for bs, be in blobs:
        t0, t1 = bs * FRAME_DURATION, be * FRAME_DURATION
        if any(n.start < t1 and n.end > t0 for n in notes):
            continue  # blob already has a note
        seg_rms = float(np.mean(rms[bs:be])) if be > bs else 0.0
        if med_note_rms > 0 and seg_rms < ENERGYBLOB_LOUD_FRAC * med_note_rms:
            continue  # too faint to be a sung note
        pitch = _tuner_pitch(y, bs, be, sr, None)
        out.append(NoteEvent(start=t0, end=t1, pitch=pitch,
                             velocity=_velocity_from_rms(seg_rms, p95_rms)))
    out.sort(key=lambda n: n.start)
    return out
