from typing import List, Optional, Tuple

import numpy as np

from .params import (
    ARTIFACT_JIT_WARBLE,
    ARTIFACT_SILENCE_VELOCITY,
    ARTIFACT_VOICED_FLOOR,
    FRAME_DURATION,
    HOP_LENGTH,
    NoteEvent,
    ONSET_GATE_DEEP_SILENT,
    PITCH_OUTLIER_WINDOW_S,
    PLAUSIBLE_DUR_FRAC,
    PLAUSIBLE_MIN_NOTE_CEIL_S,
    PLAUSIBLE_MIN_NOTE_FLOOR_S,
    REARTIC_HELD_CENTS_FLOOR,
    REARTIC_HELD_JITTER_K,
    REARTIC_LONG_RATIO,
    REARTIC_MIN_SEG_RATIO,
    REARTIC_NOTCH_DEEP,
    SAME_PITCH_CONTIG_GAP_S,
)
from .contour_energy import _build_energy_gated_contour, _contour_segment_at, _contour_segments_free
from .note_metrics import _intra_note_cents_stdev, _per_note_rms_means
from .segmentation import _strong_onset_frames, _tuner_pitch, _velocity_from_rms, _weighted_median
from .vocal_features import _cepstral_rearticulation_onsets, _detect_vibrato_regions

def _segment_by_pitch_contour(
    f0: np.ndarray,
    voiced: np.ndarray,
    rms: np.ndarray,
    n_target: int,
    p95_rms: float,
) -> List[NoteEvent]:
    """Transcribe a melodic clip from its pitch contour, anchored to `n_target`
    notes. Builds the energy-gated, flicker-filtered MIDI contour, then bisects
    the per-note minimum duration so the contour yields >= n_target stable-pitch
    plateaus, and merges any residual excess shortest-first into its
    nearest-pitch neighbour to land exactly on n_target. Returns NoteEvents
    ordered by time."""
    n = min(len(f0), len(voiced), len(rms))
    if n == 0 or n_target <= 0:
        return []
    rms = rms[:n]
    fd = FRAME_DURATION

    built = _build_energy_gated_contour(f0, voiced, rms)
    if built is None:
        return []
    sm, qpitch, gap_frames, n = built

    # Bisect the minimum-note duration for the fewest plateaus that is still
    # >= n_target (so the merge step removes as little as possible).
    lo_ms, hi_ms = 20.0, 400.0
    best = _contour_segment_at(sm, qpitch, gap_frames, n, 1)
    for _ in range(24):
        mid = 0.5 * (lo_ms + hi_ms)
        c = _contour_segment_at(sm, qpitch, gap_frames, n, max(1, int(round(mid / 1000.0 / fd))))
        if len(c) == n_target:
            best = c; break
        if len(c) > n_target:
            best = c           # still >= target, but try to thin further
            lo_ms = mid
        else:
            hi_ms = mid
    notes_idx = best

    while len(notes_idx) > n_target:
        di = int(np.argmin([e - s for s, e, _ in notes_idx]))
        cands = []
        if di > 0:
            cands.append((abs(notes_idx[di][2] - notes_idx[di - 1][2]), di - 1))
        if di < len(notes_idx) - 1:
            cands.append((abs(notes_idx[di][2] - notes_idx[di + 1][2]), di + 1))
        if not cands:
            break
        _, ni = min(cands)
        a, b = (di, ni) if di < ni else (ni, di)
        s = notes_idx[a][0]; e = notes_idx[b][1]
        seg = sm[s:e][np.isfinite(sm[s:e])]
        p = int(round(float(np.median(seg)))) if seg.size else notes_idx[a][2]
        notes_idx[a] = [s, e, p]; del notes_idx[b]

    notes: List[NoteEvent] = []
    for s, e, p in notes_idx:
        seg_rms = float(np.mean(rms[s:e])) if e > s else 0.0
        notes.append(NoteEvent(
            start=s * fd, end=e * fd,
            pitch=int(np.clip(p, 24, 96)),
            velocity=_velocity_from_rms(seg_rms, p95_rms),
        ))
    return notes


def _split_plateaus_by_rearticulation(
    plateaus: List[List[int]],
    onset_env: np.ndarray,
    rms: np.ndarray,
    f0: np.ndarray,
    voiced: np.ndarray,
    feat: "ClipFeatures",
    strong_frames: np.ndarray,
    cep_peaks: np.ndarray,
    min_spacing_frames: int,
) -> List[List[int]]:
    """Split a LONG same-pitch contour plateau at onset-confirmed re-articulation
    frames — recovering a same-pitch repeat the contour merged. Conservative by
    construction so it never carves a single sustained note: a plateau is a
    candidate only when it is longer than REARTIC_LONG_RATIO × the clip's median
    plateau, a split is taken only at a strong onset frame preceded by a DEEP RMS
    notch (re-attack drops below REARTIC_NOTCH_DEEP × the local peak), each
    resulting sub-note is >= REARTIC_MIN_SEG_RATIO × the median plateau, and the
    pitch is held either side. (cep_peaks are intentionally not used here — MFCC
    flux fires on vowel modulation within one sustained note.)"""
    if not plateaus or strong_frames.size == 0:
        return plateaus
    durs_fr = [int(e) - int(s) for s, e, _ in plateaus]
    med_fr = float(np.median(durs_fr)) if durs_fr else 0.0
    if med_fr <= 0:
        return plateaus
    long_fr = REARTIC_LONG_RATIO * med_fr
    min_seg_fr = max(min_spacing_frames, int(round(REARTIC_MIN_SEG_RATIO * med_fr)))
    held_ceiling = max(REARTIC_HELD_CENTS_FLOOR, REARTIC_HELD_JITTER_K * feat.f0_cents_jitter_typical)

    def _held(a: int, b: int) -> bool:
        seg = f0[a:b]
        vsl = voiced[a:b]
        valid = vsl & (seg > 0) & np.isfinite(seg)
        if valid.sum() < 2:
            return False
        midi = 12.0 * np.log2(seg[valid] / 440.0) + 69.0
        return float(np.std(midi * 100.0)) <= held_ceiling

    out: List[List[int]] = []
    for s, e, p in plateaus:
        s = int(s); e = int(e)
        if (e - s) < long_fr:
            out.append([s, e, p]); continue
        inner = strong_frames[(strong_frames > s + min_seg_fr) & (strong_frames < e - min_seg_fr)]
        if inner.size == 0:
            out.append([s, e, p]); continue
        seg_start = s
        for c in inner:
            c = int(c)
            if c - seg_start < min_seg_fr or e - c < min_seg_fr:
                continue
            window = rms[seg_start:c]
            if window.size == 0 or window.max() <= 0:
                continue
            deep_notch = float(window.min()) < REARTIC_NOTCH_DEEP * float(window.max())
            if deep_notch and _held(seg_start, c) and _held(c, e):
                out.append([seg_start, c, p])
                seg_start = c
        out.append([seg_start, e, p])
    return out


def _note_onset_confirmed(note: NoteEvent, strong_frames: np.ndarray, tol_frames: int) -> bool:
    """True if a confidently-articulated onset frame sits within tol_frames of
    this note's start — i.e. the note has a real attack (a fast-run note), so the
    plausibility merge must not absorb it."""
    if strong_frames.size == 0:
        return False
    sf = int(round(note.start / FRAME_DURATION))
    return bool(np.any(np.abs(strong_frames - sf) <= tol_frames))


def _collapse_vibrato_regions(
    notes: List[NoteEvent], vibrato_regions: Optional[List[Tuple[int, int]]],
) -> List[NoteEvent]:
    """Collapse a run of consecutive notes that lie (majority) inside one detected
    vibrato region into a single sustained note at the duration-weighted-median
    pitch. Without this, a wide vibrato (whose cents swing crosses semitone
    boundaries) over-segments into a stream of alternating phantom notes."""
    if not vibrato_regions or len(notes) < 2:
        return notes
    regions = [(rs * FRAME_DURATION, re_ * FRAME_DURATION) for rs, re_ in vibrato_regions]

    def _region_of(n: NoteEvent) -> int:
        dur = n.end - n.start
        if dur <= 0:
            return -1
        for k, (ts, te) in enumerate(regions):
            ov = max(0.0, min(n.end, te) - max(n.start, ts))
            if ov / dur >= 0.5:
                return k
        return -1

    out: List[NoteEvent] = []
    i = 0
    while i < len(notes):
        r = _region_of(notes[i])
        if r < 0:
            out.append(notes[i]); i += 1; continue
        j = i
        grp: List[NoteEvent] = []
        while j < len(notes) and _region_of(notes[j]) == r:
            grp.append(notes[j]); j += 1
        pitches = np.array([g.pitch for g in grp], dtype=float)
        # Only collapse a TRUE vibrato: a wobble around ONE pitch (spread <= 2
        # semitones). A fast melodic run can fool the periodicity detector
        # (notes changing at ~6 Hz look like a 6 Hz cents oscillation), but it
        # spans a wide pitch range — never collapse that, or arpeggios vanish.
        if len(grp) == 1 or (pitches.max() - pitches.min()) > 2:
            out.extend(grp)
        else:
            weights = np.array([max(g.end - g.start, 1e-6) for g in grp], dtype=float)
            p = int(round(_weighted_median(pitches, weights)))
            out.append(NoteEvent(start=grp[0].start, end=grp[-1].end,
                                 pitch=p, velocity=max(g.velocity for g in grp)))
        i = j
    return out


def _is_protected_note(
    notes: List[NoteEvent], i: int, strong_frames: np.ndarray, tol: int,
) -> bool:
    """A note is a real, protected note (never merged away by thinning) when it is
    at least the physiological floor long AND either:
      - it introduces a pitch distinct from BOTH neighbours (a melodic note the
        singer actually hit — e.g. every note of an arpeggio/scale), or
      - it carries its own onset attack (a genuine same-pitch re-articulation).
    Over-segmentation is the complement: sub-floor flickers, and same-pitch
    fragments of a held note that have no re-attack. This pitch-aware rule is
    what stops the count-prior thinner from collapsing a fast run (its notes are
    all pitch-distinct) the way a blind shortest-first merge did."""
    n = notes[i]
    if (n.end - n.start) < PLAUSIBLE_MIN_NOTE_FLOOR_S:
        return False
    if _note_onset_confirmed(n, strong_frames, tol):
        return True
    # No attack: protect only a clear melodic LEAP (>= 2 semitones to a
    # neighbour) — an arpeggio/wide-interval note. A <= 1-semitone move with no
    # attack is a sustained note's slow pitch drift crossing a semitone boundary,
    # not a re-sung note, so it merges back into its parent note.
    left_leap = abs(notes[i - 1].pitch - n.pitch) if i > 0 else 0
    right_leap = abs(notes[i + 1].pitch - n.pitch) if i < len(notes) - 1 else 0
    return max(left_leap, right_leap) >= 2


def _merge_contiguous_same_pitch(notes: List[NoteEvent]) -> List[NoteEvent]:
    """Merge adjacent notes of the SAME pitch that touch (gap <= a few frames):
    the contour split one held note at a brief breath dip / amplitude swell. This
    is the "repeated note that shouldn't be there" case. A genuine re-sung repeat
    at the same pitch is separated by an audible rest (gap > the contiguity
    tolerance) and is preserved, so staccato repeats survive."""
    if len(notes) < 2:
        return notes
    out = [notes[0]]
    for n in notes[1:]:
        prev = out[-1]
        if n.pitch == prev.pitch and (n.start - prev.end) <= SAME_PITCH_CONTIG_GAP_S:
            out[-1] = NoteEvent(start=prev.start, end=max(prev.end, n.end),
                                pitch=prev.pitch, velocity=max(prev.velocity, n.velocity))
        else:
            out.append(n)
    return out


def _merge_index_into_neighbor(notes: List[NoteEvent], i: int) -> List[NoteEvent]:
    """Merge note i into its nearest-PITCH adjacent neighbour, extending that
    neighbour's time span and keeping its pitch/velocity. Returns a new list."""
    left = i - 1 if i > 0 else -1
    right = i + 1 if i + 1 < len(notes) else -1
    if left < 0 and right < 0:
        return notes
    if left < 0:
        j = right
    elif right < 0:
        j = left
    else:
        j = left if abs(notes[i].pitch - notes[left].pitch) <= abs(notes[i].pitch - notes[right].pitch) else right
    a, b = (i, j) if i < j else (j, i)
    merged = NoteEvent(start=min(notes[a].start, notes[b].start),
                       end=max(notes[a].end, notes[b].end),
                       pitch=notes[j].pitch, velocity=notes[j].velocity)
    return notes[:a] + [merged] + notes[b + 1:]


def _reconcile_to_count_prior(
    notes: List[NoteEvent], n_notes: int, strong_frames: np.ndarray, min_spacing_frames: int,
) -> List[NoteEvent]:
    """Stage 6: use the (reliable) count estimate as a soft prior, never a hard
    anchor. When the contour-first count exceeds the estimate, thin shortest-first
    — but ONLY notes that are not onset-confirmed (no real attack). The moment the
    only candidates left are onset-confirmed real notes, stop: the count is allowed
    to drift up rather than sacrifice a genuinely-sung note. Placement is preserved
    (notes are merged into neighbours, never relocated to loud onsets)."""
    if n_notes <= 0 or len(notes) <= n_notes:
        return notes
    tol = max(1, min_spacing_frames)
    notes = list(notes)
    while len(notes) > n_notes:
        cand = -1
        cand_dur = 0.0
        for i, n in enumerate(notes):
            if _is_protected_note(notes, i, strong_frames, tol):
                continue
            d = n.end - n.start
            if cand < 0 or d < cand_dur:
                cand = i; cand_dur = d
        if cand < 0:
            break  # remaining notes are all real (melodic or attacked) — stop;
                   # let the count drift up rather than collapse a sung note.
        notes = _merge_index_into_neighbor(notes, cand)
    return notes


def _merge_short_notes(
    notes: List[NoteEvent], strong_frames: np.ndarray, min_note_s: float, tol: int,
) -> List[NoteEvent]:
    """Shortest-first: merge any non-onset-confirmed note shorter than min_note_s
    into its nearest-PITCH neighbour (extending the neighbour's span, keeping the
    neighbour's pitch/velocity). Kills micro-flickers and rounding artifacts."""
    notes = list(notes)
    while len(notes) > 1:
        cand = -1
        cand_dur = 0.0
        for i, n in enumerate(notes):
            d = n.end - n.start
            if d < min_note_s and not _is_protected_note(notes, i, strong_frames, tol):
                if cand < 0 or d < cand_dur:
                    cand = i; cand_dur = d
        if cand < 0:
            break
        notes = _merge_index_into_neighbor(notes, cand)
    return notes


def _enforce_musical_plausibility(
    notes: List[NoteEvent],
    strong_frames: np.ndarray,
    vibrato_regions: Optional[List[Tuple[int, int]]],
    min_spacing_frames: int,
) -> List[NoteEvent]:
    """Stage 4: collapse vibrato regions, then thin musically-implausible notes
    (too short / too closely spaced) unless onset-confirmed. Per-clip-adaptive."""
    notes = _collapse_vibrato_regions(notes, vibrato_regions)
    notes = _merge_contiguous_same_pitch(notes)
    if len(notes) < 2:
        return notes
    durs = np.array([n.end - n.start for n in notes], dtype=float)
    med_dur = float(np.median(durs))
    min_note_s = float(np.clip(PLAUSIBLE_DUR_FRAC * med_dur,
                               PLAUSIBLE_MIN_NOTE_FLOOR_S, PLAUSIBLE_MIN_NOTE_CEIL_S))
    tol = max(1, min_spacing_frames)
    # Merge over-segmentation (sub-floor flickers + same-pitch held-note fragments
    # with no re-attack) into neighbours; pitch-distinct/attacked notes are
    # protected. min-IOI collapse is intentionally not run: for contiguous contour
    # notes it duplicates the min-duration merge and risks clipping real fast runs.
    notes = _merge_short_notes(notes, strong_frames, min_note_s, tol)
    return notes


# Stage 5 — artifact rejection that DROPS: the contour-first path is not count-anchored, so an
# artifact note is removed outright rather than kept at the inaudible velocity floor (as the
# count-anchored path does).
def _drop_nonvocal_artifacts(
    notes: List[NoteEvent], f0: np.ndarray, voiced: np.ndarray, rms: np.ndarray,
) -> List[NoteEvent]:
    """Drop near-silent non-vocal notes — swallows, lip noise, rumble, decayed
    rests the contour tracked: mean RMS below ONSET_GATE_DEEP_SILENT × the clip's
    per-note RMS median AND lacking a stable sung pitch (unvoiced OR >3-semitone
    intra-note wobble). Real notes sit well above the silence floor with stable
    pitch, so they are never touched. Same detection as
    `_silence_near_silent_artifacts` but removes the note instead of silencing."""
    if len(notes) < 2:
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
                continue  # drop
        out.append(n)
    return out


def _drop_pitch_isolated(notes: List[NoteEvent]) -> List[NoteEvent]:
    """Drop a note whose pitch is >= an octave from the duration-context median of
    its neighbours within PITCH_OUTLIER_WINDOW_S (a pYIN octave bin-slip / harmonic
    lock — e.g. a lone C4 in a clip otherwise an octave below). Pitch-only, so it
    catches long isolated hallucinations the breath/transient filters miss;
    requires >= 3 in-window neighbours so a real phrase-edge note isn't dropped on
    thin context."""
    if len(notes) < 4:
        return notes
    starts = np.array([n.start for n in notes], dtype=float)
    pitches = np.array([n.pitch for n in notes], dtype=float)
    idx = np.arange(len(notes))
    kept: List[NoteEvent] = []
    for i, n in enumerate(notes):
        # Leave already-silenced phantoms (vel == floor) alone — they're inaudible
        # and dropping them would change a count the count-anchored path balanced.
        if n.velocity <= ARTIFACT_SILENCE_VELOCITY:
            kept.append(n); continue
        mask = (np.abs(starts - n.start) <= PITCH_OUTLIER_WINDOW_S) & (idx != i)
        if int(mask.sum()) < 3:
            kept.append(n); continue
        if abs(n.pitch - float(np.median(pitches[mask]))) >= 12.0:
            continue  # octave-isolated -> drop
        kept.append(n)
    return kept


def _drop_leading_octave_hallucination(notes: List[NoteEvent]) -> List[NoteEvent]:
    """Drop ONLY a leading note that sits >= an octave from the rest of the clip's median pitch —
    a pYIN octave slip / hallucinated first note the count-anchored picker placed ahead of the
    real opening. Restricted to the first note (and skipping already-silenced phantoms) so real
    mid-phrase octave leaps are never touched — the conservative counterpart of
    `_drop_pitch_isolated`."""
    if len(notes) < 4:
        return notes
    n0 = notes[0]
    if n0.velocity <= ARTIFACT_SILENCE_VELOCITY:
        return notes
    rest_med = float(np.median([n.pitch for n in notes[1:]]))
    if abs(n0.pitch - rest_med) >= 12.0:
        return notes[1:]
    return notes


def _contour_notes_from_plateaus(
    plateaus: List[List[int]],
    y: np.ndarray,
    sr: int,
    rms: np.ndarray,
    p95_rms: float,
) -> List[NoteEvent]:
    """Turn contour [start_frame, end_frame, pitch] plateaus into NoteEvents,
    refining each plateau's pitch with the same tuner-style weighted-median
    pYIN window the onset path uses (`_tuner_pitch`) and its velocity from RMS.
    The contour's own median pitch is coarser, so the tuner refinement keeps
    pitch identical in convention to the rest of the detector."""
    notes: List[NoteEvent] = []
    prev_pitch: Optional[int] = None
    for s, e, _p in plateaus:
        s = int(s); e = int(e)
        pitch = _tuner_pitch(y, s, e, sr, prev_pitch)
        seg_rms = float(np.mean(rms[s:e])) if e > s else 0.0
        notes.append(NoteEvent(
            start=s * FRAME_DURATION, end=e * FRAME_DURATION,
            pitch=pitch, velocity=_velocity_from_rms(seg_rms, p95_rms),
        ))
        prev_pitch = pitch
    return notes


def _detect_notes_contour_first(
    y: np.ndarray,
    sr: int,
    f0: np.ndarray,
    voiced: np.ndarray,
    rms: np.ndarray,
    onset_env: np.ndarray,
    feat: "ClipFeatures",
    ctype: str,
    p95_rms: float,
    n_notes: int,
    min_spacing_frames: int,
    vibrato_regions: Optional[List[Tuple[int, int]]] = None,
) -> Optional[List[NoteEvent]]:
    """Contour-first transcription — the new PRIMARY detection path.

    Builds the confident-note skeleton from the energy-gated pitch contour
    (count emerges from the clip, not forced to N), then:
      Stage 2 — splits same-pitch onset-confirmed re-articulations,
      Stage 3 — recovers fast runs inside over-long merged plateaus,
      Stage 4 — enforces per-clip musical plausibility (min dur / min IOI),
      Stage 5 — DROPS non-vocal / pitch-isolated artifacts,
      Stage 6 — reconciles against the soft count prior.
    (Stages 2-6 are wired in incrementally; this Stage-1 version returns the
    raw skeleton.)

    Returns None to signal a degenerate contour (almost no pitch structure),
    so the caller falls back to the onset-strength picker.
    """
    plateaus = _contour_segments_free(f0, voiced, rms)
    # Degenerate fallback: the contour found almost no pitch structure (e.g. a
    # near-monotone or unvoiced-heavy clip with no >=1-semitone boundaries).
    # Defer to the onset-strength picker rather than emit one giant note.
    if len(plateaus) < max(2, int(round(0.5 * n_notes))):
        return None

    if vibrato_regions is None:
        vibrato_regions = _detect_vibrato_regions(f0, voiced, sr, HOP_LENGTH)
    # Per-clip confidently-articulated onset frames — reused by Stage 2 (split)
    # and Stage 4 (protect onset-confirmed short notes from the merge).
    strong_frames = _strong_onset_frames(onset_env, sr, min_spacing_frames, vibrato_regions)
    cep_peaks = _cepstral_rearticulation_onsets(y, sr, HOP_LENGTH, rms)

    # Stage 2 — recover same-pitch re-articulations the contour merged.
    plateaus = _split_plateaus_by_rearticulation(
        plateaus, onset_env, rms, f0, voiced, feat,
        strong_frames, cep_peaks, min_spacing_frames,
    )

    notes = _contour_notes_from_plateaus(plateaus, y, sr, rms, p95_rms)
    # Stage 3 — run recovery is currently OFF: the count-free contour + Stage 2
    # re-articulation already resolve runs, and the only over-long plateaus that
    # remain are near-silent rests/decay tails, which the splitter wrongly carved
    # (creating zero-duration notes). Reintroduce a run-recovery pass (with an
    # energy gate) only if a real merged run is found.
    # Stage 4 — collapse true vibrato regions; thin musically-implausible notes.
    notes = _enforce_musical_plausibility(notes, strong_frames, vibrato_regions, min_spacing_frames)
    # Stage 5 — DROP non-vocal / pitch-isolated artifacts (not count-anchored).
    notes = _drop_nonvocal_artifacts(notes, f0, voiced, rms)
    notes = _drop_pitch_isolated(notes)
    # Stage 6 — soft count prior: thin over-segmentation toward the estimate
    # shortest-first, protecting onset-confirmed notes (placement is preserved).
    notes = _reconcile_to_count_prior(notes, n_notes, strong_frames, min_spacing_frames)
    return notes
