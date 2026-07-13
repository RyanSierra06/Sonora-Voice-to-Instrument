"""
Voice autotune — pitch-correct a raw VOICE recording so each sung note snaps to
the nearest note in a chosen key/scale, while keeping the original octave and the
voice timbre. This is the raw-voice counterpart of the instrument key change:
both use the same scale-snapping (`quantize_pitch_to_scale`); here we shift the
actual audio per detected note instead of rebuilding MIDI.

Reuses only what already ships: note detection (`detect_notes`), the scale
quantizer (`midi_builder.quantize_pitch_to_scale`), and pedalboard's
`PitchShift` (which preserves length). No new dependencies.
"""

import numpy as np

try:
    import pedalboard as _pb
    _HAVE_PB = True
except Exception:
    _HAVE_PB = False

from ..midi.midi_builder import quantize_sequence_to_scale


def _pitch_shift_segment(seg, sr, semitones):
    """Pitch-shift a mono segment by `semitones` (length preserved)."""
    if not _HAVE_PB or seg.size == 0:
        return seg
    board = _pb.Pedalboard([_pb.PitchShift(semitones=float(semitones))])
    wet = board(seg.reshape(1, -1), sr)  # (1, N) in -> (1, N) out
    wet = np.asarray(wet, dtype=np.float32).reshape(-1)
    if wet.shape[0] >= seg.shape[0]:
        return wet[: seg.shape[0]]
    out = np.zeros_like(seg)
    out[: wet.shape[0]] = wet
    return out


def retune_to_targets(y, sr, notes, targets):
    """Return a copy of mono `y` with each note shifted to an EXPLICIT target pitch.

    `targets[i]` is the absolute MIDI pitch for `notes[i]`. Each note's audio is
    pitch-shifted by (target - detected pitch) with 5 ms raised-cosine edge
    crossfades so the splices can't click; regions with no note are left
    untouched. This is the per-note-editor counterpart of `autotune_to_scale`:
    same shifting machinery, but the caller supplies the targets directly instead
    of snapping to a scale. Returns `y` unchanged when pedalboard is unavailable.
    """
    y = np.asarray(y, dtype=np.float32).reshape(-1)
    if not _HAVE_PB:
        return y

    out = y.copy()
    n_total = out.shape[0]
    xfade = max(1, int(0.005 * sr))  # 5 ms raised-cosine edge crossfade

    for note, target in zip(notes, targets):
        shift = float(target) - float(note.pitch)
        if abs(shift) < 0.01:
            continue

        s = max(0, int(note.start * sr))
        e = min(n_total, int(note.end * sr))
        if e - s < 2 * xfade + 8:
            continue  # too short to shift cleanly

        seg = y[s:e]
        wet = _pitch_shift_segment(seg, sr, shift)

        # Crossfade the shifted segment back over the dry at both edges so the
        # splice can't click.
        m = wet.shape[0]
        ramp = (0.5 * (1.0 - np.cos(np.linspace(0.0, np.pi, xfade)))).astype(np.float32)
        blended = wet.copy()
        # Leading edge: dry -> wet (fade wet in). Trailing edge: wet -> dry (fade
        # wet out) so the splice back into the untouched tail can't click.
        blended[:xfade] = seg[:xfade] * (1.0 - ramp) + wet[:xfade] * ramp
        blended[m - xfade:] = wet[m - xfade:] * (1.0 - ramp) + seg[m - xfade:] * ramp
        out[s:e] = blended

    return out


def autotune_to_scale(y, sr, notes, key_root, scale="major"):
    """Return a copy of mono `y` with each detected note snapped to key_root's scale.

    Each NoteEvent's center pitch is moved to an in-scale degree by pitch-shifting
    just that note's audio. Snapping is contour-preserving over the melody, so two
    distinct adjacent notes never collapse onto the same pitch (see
    `quantize_sequence_to_scale`). Regions with no detected note are left untouched
    — the voice is never silenced. Returns `y` unchanged when key_root is out of
    range (None / no key).
    """
    y = np.asarray(y, dtype=np.float32).reshape(-1)
    if key_root is None or key_root < 0 or key_root > 11 or not _HAVE_PB:
        return y

    # Contour-preserving targets for the whole melody, then shift to them.
    targets = quantize_sequence_to_scale([n.pitch for n in notes], key_root, scale)
    return retune_to_targets(y, sr, notes, targets)
