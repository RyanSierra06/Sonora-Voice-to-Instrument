"""
Simple MIDI builder — converts note events to MIDI files.

Supports styled notes (articulation + dynamic velocity) when available.
Just clean note-on/note-off events with velocity and duration scaling.
"""

import pretty_midi

from ..instruments import resolve_program, resolve_keyrange

# General MIDI instrument name mapping
GM_INSTRUMENTS = {name.lower(): i for i, name in enumerate(
    [pretty_midi.program_to_instrument_name(p) for p in range(128)]
)}

MIN_NOTE_DURATION = 0.05  # 50ms minimum

# Scale degree sets (semitone offsets from the root pitch class).
SCALE_DEGREES = {
    "major": (0, 2, 4, 5, 7, 9, 11),
    "minor": (0, 2, 3, 5, 7, 8, 10),  # natural minor
}


def quantize_pitch_to_scale(pitch, key_root, scale="major"):
    """Snap a MIDI pitch to the nearest note in key_root's scale.

    key_root is a pitch class 0-11 (0=C ... 11=B). The octave is preserved —
    we only nudge within a few semitones to the closest in-scale degree. On a
    tie (e.g. a tritone exactly between two degrees) we snap downward.
    Returns pitch unchanged when key_root is out of range or the scale is
    unknown.
    """
    if key_root is None or key_root < 0 or key_root > 11:
        return pitch
    degrees = SCALE_DEGREES.get(scale, SCALE_DEGREES["major"])
    pc = (pitch - key_root) % 12
    # Smallest signed distance to a scale degree, comparing each degree in the
    # octave below, at, and above so wrap-around (e.g. B -> C) is handled.
    best_delta = None
    for octave in (-12, 0, 12):
        for d in degrees:
            delta = (d + octave) - pc
            if best_delta is None or abs(delta) < abs(best_delta) or (
                abs(delta) == abs(best_delta) and delta < best_delta
            ):
                best_delta = delta
    snapped = pitch + best_delta
    return max(0, min(127, snapped))


def _scale_pcs(key_root, scale):
    """Set of allowed pitch classes (0-11) for key_root's scale."""
    degrees = SCALE_DEGREES.get(scale, SCALE_DEGREES["major"])
    return {(key_root + d) % 12 for d in degrees}


def _next_in_scale_above(m, pcs):
    """Smallest MIDI pitch strictly above m whose pitch class is in pcs."""
    p = m + 1
    for _ in range(12):
        if (p % 12) in pcs:
            return p
        p += 1
    return m + 1  # unreachable for a non-empty scale


def _next_in_scale_below(m, pcs):
    """Largest MIDI pitch strictly below m whose pitch class is in pcs."""
    p = m - 1
    for _ in range(12):
        if (p % 12) in pcs:
            return p
        p -= 1
    return m - 1


def nearest_in_scale_within(value, lokey, hikey, key_root, scale="major"):
    """Nearest in-scale MIDI pitch to `value` that lies within [lokey, hikey].

    Used only for the rare instrument whose playable range is narrower than an
    octave, where octave-shifting can't land an in-scale note inside the range.
    Guarantees we never emit an out-of-key note.
    """
    pcs = _scale_pcs(key_root, scale)
    lo = max(0, int(lokey))
    hi = min(127, int(hikey))
    best, best_dist = None, None
    for p in range(lo, hi + 1):
        if (p % 12) in pcs:
            d = abs(p - value)
            if best is None or d < best_dist:
                best, best_dist = p, d
    return best if best is not None else max(lo, min(hi, int(value)))


def quantize_sequence_to_scale(pitches, key_root, scale="major"):
    """Snap a melody (pitches in time order) to key_root's scale while PRESERVING
    its contour: consecutive notes that differ in the original stay different, and
    the up/down direction relative to the previous note is kept; equal notes stay
    equal.

    Plain nearest-snapping (`quantize_pitch_to_scale`) collapses two distinct
    chromatic-neighbour notes onto the same scale degree (e.g. C and C# -> C),
    flattening the melody. Nearest-snapping is order-preserving (never reverses
    direction, only flattens), so we only need to nudge a *collapsed* note to the
    next in-scale degree in the original direction. Returns pitches unchanged when
    key_root is out of range.
    """
    if key_root is None or key_root < 0 or key_root > 11:
        return [int(p) for p in pitches]
    pcs = _scale_pcs(key_root, scale)
    out = []
    for i, p in enumerate(pitches):
        base = quantize_pitch_to_scale(int(round(p)), key_root, scale)
        if i == 0:
            out.append(base)
            continue
        prev_o = pitches[i - 1]
        prev_s = out[-1]
        if p > prev_o:        # melody went up -> snapped must go strictly up
            s = base if base > prev_s else _next_in_scale_above(prev_s, pcs)
        elif p < prev_o:      # went down -> strictly down
            s = base if base < prev_s else _next_in_scale_below(prev_s, pcs)
        else:                 # same note -> identical (even after a prior nudge)
            s = prev_s
        out.append(max(0, min(127, s)))
    return out


def build_midi(notes, instrument="Acoustic Grand Piano", velocity_scale=1.0,
               key_root=-1, scale="major"):
    """
    Build a PrettyMIDI object from note events.

    Args:
        notes: List of NoteEvent(start, end, pitch, velocity).
        instrument: General MIDI instrument name.
        velocity_scale: Multiply velocities by this factor.
        key_root: Pitch class 0-11 to auto-tune notes into (-1 = no snapping).
        scale: "major" or "minor" — the scale used when key_root is set.

    Returns:
        pretty_midi.PrettyMIDI object.
    """
    midi = pretty_midi.PrettyMIDI(initial_tempo=120.0)

    # Resolve instrument program number
    program = _resolve_program(instrument)
    is_drums = False
    inst = pretty_midi.Instrument(program=program, is_drum=is_drums)

    # Octave-fit: shift the melody into the instrument's playable range so a low
    # vocal hum doesn't render as silence on a narrow/high instrument (e.g. bells).
    lokey, hikey = resolve_keyrange(instrument)
    shift = _octave_fit_shift([n.pitch for n in notes], lokey, hikey)

    # Key snapping is contour-preserving over the whole melody (snap before the
    # instrument-range clamp so distinct notes don't merge). No key -> identity.
    shifted = [n.pitch + shift for n in notes]
    if key_root is not None and key_root >= 0:
        snapped = quantize_sequence_to_scale(shifted, key_root, scale)
    else:
        snapped = shifted

    for note, snap in zip(notes, snapped):
        # Use dynamic_velocity if available (StyledNote), otherwise original
        base_vel = getattr(note, "dynamic_velocity", note.velocity)
        velocity = max(1, min(127, int(base_vel * velocity_scale)))

        note_end = _resolve_note_end(note)

        # Fit into the instrument's playable range WITHOUT leaving the key: octave
        # shifts preserve pitch class, so move by octaves into range rather than
        # clamping to a (possibly out-of-scale) boundary.
        pitch = snap
        if key_root is not None and key_root >= 0:
            while pitch > hikey:
                pitch -= 12
            while pitch < lokey:
                pitch += 12
            pitch = max(0, min(127, pitch))
            if pitch < lokey or pitch > hikey:  # range < 1 octave (rare)
                pitch = nearest_in_scale_within(pitch, lokey, hikey, key_root, scale)
        else:
            pitch = max(0, min(127, pitch))
            if lokey > 0 or hikey < 127:
                pitch = max(lokey, min(hikey, pitch))
        midi_note = pretty_midi.Note(
            velocity=velocity,
            pitch=pitch,
            start=note.start,
            end=note_end,
        )
        inst.notes.append(midi_note)

    midi.instruments.append(inst)
    return midi


def _octave_fit_shift(pitches, lokey, hikey):
    """Whole-octave shift that best moves the melody into [lokey, hikey].

    Returns 0 for full-range instruments or when the melody already fits."""
    if not pitches or (lokey <= 0 and hikey >= 127):
        return 0
    pmin, pmax = min(pitches), max(pitches)
    shift = 0
    while pmax + shift > hikey:
        shift -= 12
    while pmin + shift < lokey:
        shift += 12
    return shift


def _resolve_note_end(note):
    """End time for a NoteEvent/StyledNote: absolute release_time when present,
    otherwise the detected end. MIN_NOTE_DURATION is the only floor."""
    detected_end = max(note.end, note.start + MIN_NOTE_DURATION)
    release_time = getattr(note, "release_time", None)
    if release_time is not None:
        end = min(detected_end, max(release_time, note.start + MIN_NOTE_DURATION))
        return end
    return detected_end


def build_drum_midi(drum_hits, velocity_scale=1.0):
    """
    Build a PrettyMIDI object for drum/percussion hits.

    Uses MIDI channel 10 (General MIDI percussion channel).
    Drum hits have short fixed duration except open hi-hat.

    Args:
        drum_hits: List of NoteEvent with pitch = GM drum note number.
        velocity_scale: Multiply velocities by this factor.

    Returns:
        pretty_midi.PrettyMIDI object.
    """
    midi = pretty_midi.PrettyMIDI(initial_tempo=120.0)
    inst = pretty_midi.Instrument(program=0, is_drum=True)

    DRUM_HIT_DURATION = 0.10  # 100ms for percussive hits
    OPEN_HIHAT = 46

    for hit in drum_hits:
        velocity = max(1, min(127, int(hit.velocity * velocity_scale)))

        # Open hi-hat keeps its detected duration; others get short fixed duration
        if hit.pitch == OPEN_HIHAT:
            duration = max(hit.end - hit.start, MIN_NOTE_DURATION)
        else:
            duration = DRUM_HIT_DURATION

        midi_note = pretty_midi.Note(
            velocity=velocity,
            pitch=max(0, min(127, hit.pitch)),
            start=hit.start,
            end=hit.start + duration,
        )
        inst.notes.append(midi_note)

    midi.instruments.append(inst)
    return midi


def build_chord_midi(chord_groups, instrument="Church Organ", velocity_scale=1.0,
                     key_root=-1, scale="major"):
    """
    Build a PrettyMIDI object with chords (multiple simultaneous notes).

    Args:
        chord_groups: List of lists of NoteEvent — each inner list is one chord.
        instrument: General MIDI instrument name.
        velocity_scale: Multiply velocities by this factor.
        key_root: Pitch class 0-11 to auto-tune notes into (-1 = no snapping).
        scale: "major" or "minor" — the scale used when key_root is set.

    Returns:
        pretty_midi.PrettyMIDI object.
    """
    midi = pretty_midi.PrettyMIDI(initial_tempo=120.0)
    program = _resolve_program(instrument)
    inst = pretty_midi.Instrument(program=program, is_drum=False)

    for chord in chord_groups:
        for note in chord:
            base_vel = getattr(note, "dynamic_velocity", note.velocity)
            velocity = max(1, min(127, int(base_vel * velocity_scale)))

            note_end = _resolve_note_end(note)

            pitch = max(0, min(127, note.pitch))
            if key_root is not None and key_root >= 0:
                pitch = quantize_pitch_to_scale(pitch, key_root, scale)
            midi_note = pretty_midi.Note(
                velocity=velocity,
                pitch=pitch,
                start=note.start,
                end=note_end,
            )
            inst.notes.append(midi_note)

    midi.instruments.append(inst)
    return midi


def save_midi(midi_obj, path):
    """Write PrettyMIDI object to a .mid file."""
    midi_obj.write(path)


def _resolve_program(instrument_name):
    """Resolve instrument name to GM program number."""
    # Registry override first (new EDM instruments map to explicit programs).
    # Returns None for unregistered names so existing GM resolution is unchanged.
    registry_program = resolve_program(instrument_name)
    if registry_program is not None:
        return registry_program

    # Exact match
    try:
        return pretty_midi.instrument_name_to_program(instrument_name)
    except ValueError:
        pass

    # Case-insensitive fuzzy match
    name_lower = instrument_name.lower()
    for gm_name, program in GM_INSTRUMENTS.items():
        if name_lower in gm_name or gm_name in name_lower:
            return program

    # Default to piano
    return 0
