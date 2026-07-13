"""Envelope-bump onset filters (M7 / M9 / M16 / M17) — drop onsets explained by envelope ripple
rather than articulation."""

from typing import Dict, List, Optional

import numpy as np

from .params import (
    FRAME_DURATION,
    M16_BYPASS_RMS_SUPPORT_FLOOR,
    M17_GAP_TOL_S,
    M17_JITTER_CENTS_FLOOR,
    M17_SAME_PITCH_SEMITONES,
    M17_TYPE_GATE,
    M7_BUMP_FRACTION,
    M7_CONSISTENCY_RATIO_MAX,
    M7_PROTECT_DURATION_MULT,
    M7_PROTECT_VOICED_FLOOR,
    M9_BUMP_FRACTION,
    M9_CONSISTENCY_RATIO_MAX,
    M9_JITTER_CENTS_FLOOR,
    M9_JITTER_CENTS_SCALE,
    M9_SAME_PITCH_CENTS,
    M9_TYPE_GATE,
    NoteEvent,
)
from .note_metrics import _intra_note_cents_stdev, _per_note_rms_means


def _filter_envelope_bumps_in_consistent_clips(
    notes: List[NoteEvent],
    feat: "ClipFeatures",
    rms: Optional[np.ndarray] = None,
    m16_augmented_frames: Optional[Dict[int, str]] = None,
    voiced: Optional[np.ndarray] = None,
) -> List[NoteEvent]:
    """In clips whose inter-onset spacing has a tight distribution
    (interpeak_spacing_p75 / p25 < 2.0 = consistent articulation), drop any
    onset whose nearest-neighbor interval is below 0.4 × the clip's p25
    spacing. Such an onset is below the natural articulation rate and must
    be an envelope-bump artifact (vibrato overshoot, vowel transition).

    Self-protective on irregular clips: the consistency gate skips any clip
    where fast triplets vs slow notes coexist.
    Self-protective on globally-fast clips: the threshold is clip-local
    (0.4 × p25), so a fast clip's p25 is small and only TRULY sub-interval
    bumps get dropped.

    R23 — when m16_augmented_frames is provided, bypass the drop for any
    candidate whose own frame range overlaps a HIGH/MED augmented frame
    *and* for the immediate neighbor that defines its tight gap (because
    the tight gap is explained by a real audited onset, not a bump).
    """
    if len(notes) < 3:
        return notes
    p25 = float(feat.interpeak_spacing_ms_p25)
    p75 = float(feat.interpeak_spacing_ms_p75)
    if p25 <= 0:
        return notes
    if p75 / max(p25, 1.0) >= M7_CONSISTENCY_RATIO_MAX:
        return notes
    threshold_s = (M7_BUMP_FRACTION * p25) / 1000.0
    starts = [n.start for n in notes]

    # Protective gate: a clearly sustained tone (long + voiced + energetic
    # relative to this clip) can never be an envelope bump, so it must not be
    # dropped even when a stray double-onset on its attack makes a neighbor gap
    # look tight. Without this, two onsets on one long note's attack get
    # mutually flagged and the whole note is deleted. All thresholds clip-local.
    durations = np.array([n.end - n.start for n in notes], dtype=float)
    median_dur = float(np.median(durations)) if durations.size else 0.0
    rms_means = _per_note_rms_means(notes, rms) if rms is not None else [float("nan")] * len(notes)
    valid_rms = np.array([r for r in rms_means if not np.isnan(r)], dtype=float)
    median_rms = float(np.median(valid_rms)) if valid_rms.size else 0.0

    def _is_sustained_real_note(idx: int) -> bool:
        n = notes[idx]
        if median_dur <= 0 or (n.end - n.start) < M7_PROTECT_DURATION_MULT * median_dur:
            return False
        if rms is not None and median_rms > 0:
            rm = rms_means[idx]
            if np.isnan(rm) or rm < median_rms:
                return False
        if voiced is not None and voiced.size:
            vs = max(0, int(round(n.start / FRAME_DURATION)))
            ve = min(len(voiced), int(round(n.end / FRAME_DURATION)))
            if ve <= vs or float(np.mean(voiced[vs:ve])) < M7_PROTECT_VOICED_FLOOR:
                return False
        return True

    def _overlaps_aug(idx: int) -> bool:
        if not m16_augmented_frames or idx < 0 or idx >= len(notes):
            return False
        n = notes[idx]
        rms_len = int(rms.size) if rms is not None else 10**9
        sf = max(0, int(round(n.start / FRAME_DURATION)))
        ef = min(rms_len, int(round(n.end / FRAME_DURATION)))
        for f in range(sf, ef):
            c = m16_augmented_frames.get(f)
            if c in ("HIGH", "MED"):
                return True
        return False

    kept: List[NoteEvent] = []
    for i, n in enumerate(notes):
        prev_gap = starts[i] - starts[i - 1] if i > 0 else float("inf")
        next_gap = starts[i + 1] - starts[i] if i < len(notes) - 1 else float("inf")
        if min(prev_gap, next_gap) < threshold_s:
            if _is_sustained_real_note(i):
                kept.append(n)
                continue
            if m16_augmented_frames:
                tight_prev = prev_gap < threshold_s
                tight_next = next_gap < threshold_s
                if _overlaps_aug(i):
                    kept.append(n)
                    continue
                if tight_prev and _overlaps_aug(i - 1):
                    kept.append(n)
                    continue
                if tight_next and _overlaps_aug(i + 1):
                    kept.append(n)
                    continue
            continue
        kept.append(n)
    return kept


def _build_m16_augmented_frames(
    notes: List[NoteEvent],
    rms: np.ndarray,
    novel_frames: np.ndarray,
    novel_sources: Dict[int, int],
) -> Dict[int, str]:
    """R22 — map each M16-augmented frame to a confidence label so cascade
    filters can per-frame decide whether to bypass their drop.

    Confidence formula (per augmented note):
        sources_hit   = popcount(OR over hit frames' bitmasks)  # 1 or 2
        rms_support   = note_mean_rms / clip_per_note_rms_median
        HIGH = sources_hit == 2 AND rms_support >= M16_BYPASS_RMS_SUPPORT_FLOOR
        MED  = sources_hit == 2 XOR rms_support >= M16_BYPASS_RMS_SUPPORT_FLOOR
        LOW  = otherwise

    Per-clip adaptive: rms median and source-agreement are recomputed per
    clip; no fixed magnitudes. Empty input => empty output (no-op)."""
    out: Dict[int, str] = {}
    if novel_frames.size == 0 or not notes:
        return out
    rms_means = _per_note_rms_means(notes, rms)
    valid = [r for r in rms_means if not np.isnan(r)]
    clip_med = float(np.median(valid)) if valid else 0.0
    for i, n in enumerate(notes):
        sf = max(0, int(round(n.start / FRAME_DURATION)))
        ef = min(len(rms), int(round(n.end / FRAME_DURATION)))
        hits = [int(f) for f in novel_frames if sf <= int(f) < ef]
        if not hits:
            continue
        src_bits = 0
        for h in hits:
            src_bits |= novel_sources.get(h, 0)
        sources_hit = bin(src_bits).count("1")
        rm = rms_means[i]
        rms_support = (
            rm / clip_med if (clip_med > 0 and not np.isnan(rm)) else 0.0
        )
        if sources_hit >= 2 and rms_support >= M16_BYPASS_RMS_SUPPORT_FLOOR:
            conf = "HIGH"
        elif sources_hit >= 2 or rms_support >= M16_BYPASS_RMS_SUPPORT_FLOOR:
            conf = "MED"
        else:
            conf = "LOW"
        for h in hits:
            prev = out.get(h)
            if prev == "HIGH":
                continue
            if prev == "MED" and conf != "HIGH":
                continue
            out[h] = conf
    return out


def _filter_envelope_bumps_typea(
    notes: List[NoteEvent],
    feat: "ClipFeatures",
    f0: np.ndarray,
    voiced: np.ndarray,
    ctype: str,
) -> List[NoteEvent]:
    """M9 — type-A extension of M7 with two pitch-stability protective gates.

    For type-A clips with `interpeak_spacing_p75 / p25 < 3.5` (looser than
    M7's 2.0 to cover slightly-less-tight type-A clips), drop a candidate
    onset only if:
      (1) its nearest-neighbor interval is < 0.40 × p25 (same as M7), AND
      (2) it is within 50¢ of at least one adjacent note (same-pitch
          envelope ripple, not a real new-pitch articulation), AND
      (3) its intra-note cents-stdev exceeds max(25¢, 1.5 × clip's
          typical sub-leap jitter) (pYIN phantom, not a converged onset).

    Three gates AND'd. Type-gated to A and skipped entirely outside the
    consistency window. Designed not to overlap with M7: when M7 already
    dropped a same-onset (ratio<2.0 region), M9 finds nothing to drop."""
    if ctype not in M9_TYPE_GATE:
        return notes
    if len(notes) < 3:
        return notes
    p25 = float(feat.interpeak_spacing_ms_p25)
    p75 = float(feat.interpeak_spacing_ms_p75)
    if p25 <= 0:
        return notes
    if p75 / max(p25, 1.0) >= M9_CONSISTENCY_RATIO_MAX:
        return notes
    threshold_s = (M9_BUMP_FRACTION * p25) / 1000.0
    jitter_threshold = max(
        M9_JITTER_CENTS_FLOOR,
        M9_JITTER_CENTS_SCALE * float(feat.f0_cents_jitter_typical),
    )
    starts = [n.start for n in notes]
    kept: List[NoteEvent] = []
    for i, n in enumerate(notes):
        prev_gap = starts[i] - starts[i - 1] if i > 0 else float("inf")
        next_gap = starts[i + 1] - starts[i] if i < len(notes) - 1 else float("inf")
        if min(prev_gap, next_gap) >= threshold_s:
            kept.append(n)
            continue
        prev_diff = abs(n.pitch - notes[i - 1].pitch) * 100.0 if i > 0 else float("inf")
        next_diff = abs(n.pitch - notes[i + 1].pitch) * 100.0 if i < len(notes) - 1 else float("inf")
        same_pitch = (prev_diff <= M9_SAME_PITCH_CENTS) or (next_diff <= M9_SAME_PITCH_CENTS)
        if not same_pitch:
            kept.append(n)
            continue
        jitter = _intra_note_cents_stdev(n, f0, voiced)
        if jitter <= jitter_threshold:
            kept.append(n)
            continue
        # All three gates tripped — drop as envelope-bump artifact.
    return kept


def _filter_typec_same_pitch_sandwich(
    notes: List[NoteEvent],
    f0: np.ndarray,
    voiced: np.ndarray,
    ctype: str,
) -> List[NoteEvent]:
    """M17 (R24) — Type-C same-pitch sandwich filter.

    Drops an interior note iff ALL four gates trip:
      (1) ctype == "C"
      (2) sandwich: both immediate-prev and immediate-next notes are
          within M17_SAME_PITCH_SEMITONES (50¢)
      (3) zero-silence-gap on BOTH sides (within M17_GAP_TOL_S tolerance —
          ≈ 2 frames, allows segmentation FP rounding)
      (4) intra-note cents-stdev ≤ M17_JITTER_CENTS_FLOOR (sustained pYIN
          convergence — no real-onset attack noise)

    Inverse of M9: M9 drops HIGH-jitter same-pitch envelope bumps (real
    onsets where pYIN didn't converge); M17 drops LOW-jitter same-pitch
    sustained-fragment splits (the picker over-segmented a held pitch
    that pYIN is converged on). Type-gated to C — Type-A is covered by
    M9, sustained types (S/V) by M1, and M/F have different overcount
    failure modes."""
    if ctype not in M17_TYPE_GATE:
        return notes
    if len(notes) < 3:
        return notes
    kept: List[NoteEvent] = []
    for i, n in enumerate(notes):
        if i == 0 or i == len(notes) - 1:
            kept.append(n)
            continue
        prev_n = notes[i - 1]
        next_n = notes[i + 1]
        same_prev = abs(n.pitch - prev_n.pitch) <= M17_SAME_PITCH_SEMITONES
        same_next = abs(n.pitch - next_n.pitch) <= M17_SAME_PITCH_SEMITONES
        if not (same_prev and same_next):
            kept.append(n)
            continue
        gap_prev = n.start - prev_n.end
        gap_next = next_n.start - n.end
        if gap_prev > M17_GAP_TOL_S or gap_next > M17_GAP_TOL_S:
            kept.append(n)
            continue
        jitter = _intra_note_cents_stdev(n, f0, voiced)
        if jitter > M17_JITTER_CENTS_FLOOR:
            kept.append(n)
            continue
        # All four gates tripped — drop as sandwich-fragment artifact.
    return kept
