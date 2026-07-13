from typing import List

import numpy as np

from .params import (
    FRAME_DURATION,
    M11_MIN_FRAMES,
    NoteEvent,
)

def _per_note_rms_means(notes: List[NoteEvent], rms: np.ndarray) -> List[float]:
    """Per-note mean RMS over the note's frame window. Returns NaN for notes
    shorter than M11_MIN_FRAMES. Matches M11's byte-for-byte convention so
    R22's M16 confidence computation uses the same RMS definition M11 uses
    for its silent-gap gate."""
    out: List[float] = []
    for n in notes:
        s = max(0, int(round(n.start / FRAME_DURATION)))
        e = min(len(rms), int(round(n.end / FRAME_DURATION)))
        if e - s < M11_MIN_FRAMES:
            out.append(float("nan"))
            continue
        out.append(float(np.mean(rms[s:e])))
    return out


def _intra_note_cents_stdev(note: NoteEvent, f0: np.ndarray, voiced: np.ndarray) -> float:
    """Cents-stdev of voiced f0 frames inside the note window. Returns 0.0
    if too few voiced frames to compute. Used by M9 to distinguish stable
    real-onset frames (pYIN converged) from unstable phantom-onset frames
    (pYIN averaging across a vowel/breath transition)."""
    s_frame = max(0, int(round(note.start / FRAME_DURATION)))
    e_frame = min(len(f0), int(round(note.end / FRAME_DURATION)))
    if e_frame - s_frame < 2:
        return 0.0
    seg_f0 = f0[s_frame:e_frame]
    seg_voiced = voiced[s_frame:e_frame]
    valid = seg_voiced & (seg_f0 > 0)
    if valid.sum() < 2:
        return 0.0
    midi = 12.0 * np.log2(seg_f0[valid] / 440.0) + 69.0
    return float(np.std(midi * 100.0))
