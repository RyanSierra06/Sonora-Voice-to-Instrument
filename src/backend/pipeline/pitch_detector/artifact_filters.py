"""Artifact rejection (M1 / M2, unified M11-M15, leading transient, near-silent silencing) — drop
or mute notes that cannot be real singing."""

from typing import Dict, List, Optional, Tuple

import numpy as np

from .params import (
    ARTIFACT_BREATH_GAP_MS,
    ARTIFACT_JIT_MIN,
    ARTIFACT_JIT_WARBLE,
    ARTIFACT_LEAP_CENTS,
    ARTIFACT_MAD_K,
    ARTIFACT_MIN_NOTES,
    ARTIFACT_RMS_DEEP,
    ARTIFACT_RMS_FLOOR,
    ARTIFACT_RMS_MID,
    ARTIFACT_SHORT_DEEP,
    ARTIFACT_SHORT_MID,
    ARTIFACT_SILENCE_VELOCITY,
    ARTIFACT_TYPE_GATE,
    ARTIFACT_VOICED_FLOOR,
    FRAME_DURATION,
    LEAD_TRANSIENT_MAX_DUR_MS,
    LEAD_TRANSIENT_MIN_GAP_MS,
    LEAD_TRANSIENT_MIN_NOTES,
    LEAD_TRANSIENT_RMS_FRACTION,
    LEAD_TRANSIENT_VOICED_CEIL,
    NoteEvent,
    ONSET_GATE_DEEP_SILENT,
    PITCH_OUTLIER_MAX_DUR_S,
    PITCH_OUTLIER_ST,
    PITCH_OUTLIER_WINDOW_S,
    SUSTAINED_NOTE_FLOOR_S,
)
from .note_metrics import _intra_note_cents_stdev, _per_note_rms_means


def _filter_pitch_outliers(notes: List[NoteEvent]) -> List[NoteEvent]:
    """Drop notes whose pitch is > 18 ST away from their local 2-second
    pitch context AND whose duration < 250 ms. Such combinations are
    physiologically incompatible with real singing — they are almost always
    pYIN bin-slip errors triggered by breath transients."""
    if len(notes) < 2:
        return notes
    starts = np.array([n.start for n in notes], dtype=float)
    pitches = np.array([n.pitch for n in notes], dtype=float)
    kept: List[NoteEvent] = []
    for i, note in enumerate(notes):
        mask = (np.abs(starts - note.start) <= PITCH_OUTLIER_WINDOW_S) & (np.arange(len(notes)) != i)
        if mask.sum() == 0:
            kept.append(note)
            continue
        neigh_median = float(np.median(pitches[mask]))
        diff_st = abs(note.pitch - neigh_median)
        dur = note.end - note.start
        if diff_st > PITCH_OUTLIER_ST and dur < PITCH_OUTLIER_MAX_DUR_S:
            continue
        kept.append(note)
    return kept


def _filter_sustained_short_notes(notes: List[NoteEvent], ctype: str) -> List[NoteEvent]:
    """For clips classified as sustained-tone (S) or vibrato (V), drop any
    note shorter than 50 ms. Such notes can't be real in a sustained
    context — the floor is well below the 80 ms shortest-syllable threshold,
    so it only catches tracker noise at clip boundaries or breath ghosts."""
    if ctype not in ("S", "V"):
        return notes
    return [n for n in notes if (n.end - n.start) >= SUSTAINED_NOTE_FLOOR_S]


def _artifact_mad_cap(scores: List[float]) -> set:
    """Robust drop cap shared by the short-jittery and pitch-leap morphologies:
    with one candidate, drop it; with several, drop only the robust outliers
    (> median + 1.5·MAD of the candidate-set score)."""
    if len(scores) <= 1:
        return set(range(len(scores)))
    arr = np.asarray(scores, dtype=float)
    med = float(np.median(arr))
    mad = float(np.median(np.abs(arr - med)))
    thr = med + ARTIFACT_MAD_K * mad
    return {k for k, s in enumerate(scores) if s > thr}


def _silence_near_silent_artifacts(
    notes: List[NoteEvent],
    f0: np.ndarray,
    voiced: np.ndarray,
    rms: np.ndarray,
) -> List[NoteEvent]:
    """Count-neutral: a note whose whole-note window is silence-adjacent (< 5%
    of the clip's per-note RMS median ≈ 26 dB down) AND lacks a stable sung
    pitch (unvoiced OR > 3-semitone intra-note wobble) is a swallow / lip noise
    / rumble, not a sung note. We keep it in the list (so the count is
    untouched) but drop its velocity to the inaudible MIDI floor, so the
    conversion does not *play* it. Runs on all types — real notes sit well
    above the silence floor with stable pitch, so they are never touched."""
    if not notes:
        return notes
    rms_means = _per_note_rms_means(notes, rms)
    valid = [r for r in rms_means if not np.isnan(r)]
    if not valid:
        return notes
    med = float(np.median(valid))
    if med <= 0:
        return notes
    out: List[NoteEvent] = []
    for i, n in enumerate(notes):
        rr = rms_means[i] / med if not np.isnan(rms_means[i]) else 1.0
        if rr < ONSET_GATE_DEEP_SILENT:
            vs = max(0, int(round(n.start / FRAME_DURATION)))
            ve = min(len(voiced), int(round(n.end / FRAME_DURATION)))
            vfrac = float(np.mean(voiced[vs:ve])) if ve > vs else 0.0
            jit = _intra_note_cents_stdev(n, f0, voiced)
            if vfrac < ARTIFACT_VOICED_FLOOR or jit > ARTIFACT_JIT_WARBLE:
                out.append(n._replace(velocity=ARTIFACT_SILENCE_VELOCITY))
                continue
        out.append(n)
    return out


def _filter_artifact_phantoms(
    notes: List[NoteEvent],
    f0: np.ndarray,
    voiced: np.ndarray,
    rms: np.ndarray,
    feat: "ClipFeatures",
    ctype: str,
    m16_augmented_frames: Optional[Dict[int, str]] = None,
) -> List[NoteEvent]:
    """Unified Group-A artifact suppression (replaces M11–M15). See the block
    comment above for the physiology rationale and verification."""
    if ctype not in ARTIFACT_TYPE_GATE:
        return notes
    n = len(notes)
    if n < ARTIFACT_MIN_NOTES:
        return notes

    rms_means = _per_note_rms_means(notes, rms)
    valid = [r for r in rms_means if not np.isnan(r)]
    if len(valid) < ARTIFACT_MIN_NOTES:
        return notes
    med_rms = float(np.median(valid))
    if med_rms <= 0.0:
        return notes
    durs = np.array([nt.end - nt.start for nt in notes], dtype=float)
    med_dur = float(np.median(durs))
    if med_dur <= 0.0:
        return notes

    rrel = np.array([
        (rms_means[i] / med_rms) if not np.isnan(rms_means[i]) else np.nan
        for i in range(n)
    ])
    jit = np.array([_intra_note_cents_stdev(nt, f0, voiced) for nt in notes])
    drr = durs / med_dur
    vf = np.empty(n)
    pdif = np.empty(n)
    for i, nt in enumerate(notes):
        vs = max(0, int(round(nt.start / FRAME_DURATION)))
        ve = min(len(voiced), int(round(nt.end / FRAME_DURATION)))
        vf[i] = float(np.mean(voiced[vs:ve])) if ve > vs else np.nan
        pp = abs(nt.pitch - notes[i - 1].pitch) * 100.0 if i > 0 else np.nan
        pn = abs(nt.pitch - notes[i + 1].pitch) * 100.0 if i < n - 1 else np.nan
        with np.errstate(all="ignore"):
            pdif[i] = np.nanmax([pp, pn]) if (i > 0 or i < n - 1) else np.nan

    def byp(i, tiers=("HIGH", "MED")):
        if not m16_augmented_frames:
            return False
        sf = max(0, int(round(notes[i].start / FRAME_DURATION)))
        ef = int(round(notes[i].end / FRAME_DURATION))
        for fr in range(sf, ef):
            if m16_augmented_frames.get(fr) in tiers:
                return True
        return False

    def q(i, floor):
        return (not np.isnan(rrel[i])) and rrel[i] < floor

    drops: set = set()
    # Silent-gap cluster (was M11): self-quiet AND a neighbor also self-quiet.
    for i in range(n):
        if byp(i):
            continue
        prev_q = q(i - 1, ARTIFACT_RMS_DEEP) if i > 0 else False
        next_q = q(i + 1, ARTIFACT_RMS_DEEP) if i < n - 1 else False
        if q(i, ARTIFACT_RMS_DEEP) and (prev_q or next_q):
            drops.add(i)
    # Jitter-warble (was M14): intra-note spread > 3 semitones AND (neighbor
    # also warbling OR a quiet endpoint).
    for i in range(n):
        if byp(i) or i in drops:
            continue
        if np.isnan(jit[i]) or jit[i] <= ARTIFACT_JIT_WARBLE:
            continue
        nbr = ((i > 0 and not np.isnan(jit[i - 1]) and jit[i - 1] > ARTIFACT_JIT_WARBLE)
               or (i < n - 1 and not np.isnan(jit[i + 1]) and jit[i + 1] > ARTIFACT_JIT_WARBLE))
        quiet_end = (i in (0, n - 1)) and q(i, ARTIFACT_RMS_FLOOR)
        if nbr or quiet_end:
            drops.add(i)
    # Pitch-leap short-quiet (was M13): wide leap AND quiet-ish AND short,
    # MAD-capped so only the joint-extremity outliers drop.
    cand13: List[Tuple[int, float]] = []
    for i in range(1, n - 1):
        if byp(i) or i in drops:
            continue
        if (not np.isnan(drr[i]) and drr[i] < ARTIFACT_SHORT_MID
                and q(i, ARTIFACT_RMS_MID)
                and not np.isnan(pdif[i]) and pdif[i] > ARTIFACT_LEAP_CENTS):
            score = pdif[i] / max(rrel[i], 1e-6) / max(drr[i], 1e-6)
            cand13.append((i, score))
    for k in _artifact_mad_cap([s for _, s in cand13]):
        drops.add(cand13[k][0])
    # Short-jittery (was M12): very short AND jittery for this clip, MAD-capped.
    # Defers to ANY M16 augmentation tier (incl. LOW): a jitter-only drop yields
    # to any independent onset evidence.
    cand12: List[Tuple[int, float]] = []
    for i in range(n):
        if byp(i, ("HIGH", "MED", "LOW")) or i in drops:
            continue
        if (not np.isnan(drr[i]) and drr[i] < ARTIFACT_SHORT_DEEP
                and not np.isnan(jit[i]) and jit[i] > ARTIFACT_JIT_MIN):
            cand12.append((i, jit[i]))
    for k in _artifact_mad_cap([s for _, s in cand12]):
        drops.add(cand12[k][0])
    # Breath-tail (was M15) LAST, on survivors: low voicing, not vanishingly
    # quiet, after a long gap measured against the previous SURVIVING note
    # (mirrors the cascade recomputing prev-gap once earlier drops removed the
    # intervening notes).
    prev_start = None
    for i in range(n):
        if i in drops:
            continue
        if prev_start is not None and not byp(i):
            sgap = (notes[i].start - prev_start) * 1000.0
            if (not np.isnan(vf[i]) and vf[i] < ARTIFACT_VOICED_FLOOR
                    and not np.isnan(rrel[i]) and rrel[i] > ARTIFACT_RMS_FLOOR
                    and sgap > ARTIFACT_BREATH_GAP_MS):
                drops.add(i)
                continue
        prev_start = notes[i].start

    return [nt for i, nt in enumerate(notes) if i not in drops]


def _filter_leading_transient(
    notes: List[NoteEvent],
    voiced: np.ndarray,
    rms: np.ndarray,
) -> List[NoteEvent]:
    """Drop a leading non-pitched transient (e.g. bumping the laptop before
    singing). Removes ONLY the first note, and only when ALL hold: it is
    unvoiced, far quieter than the clip's real notes, and separated from the
    first true note by a real gap."""
    if len(notes) < LEAD_TRANSIENT_MIN_NOTES:
        return notes
    if rms is None or voiced is None or rms.size == 0 or voiced.size == 0:
        return notes

    n0 = notes[0]
    # Brevity — a bump is a brief transient; a sustained sound (even an unvoiced
    # breath/whisper onset) is not what this filter targets.
    if (n0.end - n0.start) * 1000.0 > LEAD_TRANSIENT_MAX_DUR_MS:
        return notes
    # Isolation — a sung consonant attack flows straight into its vowel; a bump
    # sits alone before the first note.
    if (notes[1].start - n0.start) * 1000.0 < LEAD_TRANSIENT_MIN_GAP_MS:
        return notes
    # Unvoiced — no pitch content anywhere in the segment.
    vs = max(0, int(round(n0.start / FRAME_DURATION)))
    ve = min(len(voiced), int(round(n0.end / FRAME_DURATION)))
    if ve <= vs or float(np.mean(voiced[vs:ve])) >= LEAD_TRANSIENT_VOICED_CEIL:
        return notes
    # Low energy relative to the clip's real (non-leading) notes.
    rms_means = _per_note_rms_means(notes, rms)
    rest = np.array([r for r in rms_means[1:] if not np.isnan(r)], dtype=float)
    r0 = rms_means[0]
    if rest.size == 0 or np.isnan(r0):
        return notes
    median_rest = float(np.median(rest))
    if median_rest <= 0 or r0 >= LEAD_TRANSIENT_RMS_FRACTION * median_rest:
        return notes
    return notes[1:]
