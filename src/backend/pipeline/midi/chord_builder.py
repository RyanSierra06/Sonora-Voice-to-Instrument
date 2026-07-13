"""
Chord builder — constructs diatonic triads around detected notes.

Analyzes the key of the audio clip using Krumhansl-Schmuckler algorithm,
then builds major/minor/diminished triads for each note based on its
position in the detected key.
"""

from collections import namedtuple

import numpy as np

NoteEvent = namedtuple("NoteEvent", ["start", "end", "pitch", "velocity"])

# Krumhansl-Schmuckler key profiles
# Major key profile (Krumhansl & Kessler, 1982)
MAJOR_PROFILE = np.array([
    6.35, 2.23, 3.48, 2.33, 4.38, 4.09,
    2.52, 5.19, 2.39, 3.66, 2.29, 2.88,
])

# Minor key profile (Krumhansl & Kessler, 1982)
MINOR_PROFILE = np.array([
    6.33, 2.68, 3.52, 5.38, 2.60, 3.53,
    2.54, 4.75, 3.98, 2.69, 3.34, 3.17,
])

# Scale intervals (semitones from root)
MAJOR_SCALE = [0, 2, 4, 5, 7, 9, 11]
MINOR_SCALE = [0, 2, 3, 5, 7, 8, 10]

# Chord quality by scale degree (0-indexed)
# major key: I=maj, ii=min, iii=min, IV=maj, V=maj, vi=min, vii=dim
MAJOR_KEY_QUALITIES = ["major", "minor", "minor", "major", "major", "minor", "dim"]
# minor key: i=min, ii=dim, III=maj, iv=min, v=min, VI=maj, VII=maj
MINOR_KEY_QUALITIES = ["minor", "dim", "major", "minor", "minor", "major", "major"]

# Triad intervals in semitones (from root)
TRIAD_INTERVALS = {
    "major": [0, 4, 7],       # root, major 3rd, perfect 5th
    "minor": [0, 3, 7],       # root, minor 3rd, perfect 5th
    "dim":   [0, 3, 6],       # root, minor 3rd, diminished 5th
}

# Minimum notes needed for reliable key detection
MIN_NOTES_FOR_KEY = 6

# Don't add octave doubling below this MIDI pitch (too muddy)
OCTAVE_DOUBLE_MIN = 36


def build_chords(notes):
    """
    Build diatonic triads around each detected note.

    Args:
        notes: List of NoteEvent or StyledNote objects.

    Returns:
        List of chord groups, where each group is a list of NoteEvent
        objects sharing the same start/end/velocity but different pitches.
    """
    if not notes:
        return []

    # Detect the key of the piece
    root_pc, mode = detect_key(notes)
    scale = _get_scale(root_pc, mode)
    qualities = MAJOR_KEY_QUALITIES if mode == "major" else MINOR_KEY_QUALITIES

    chord_groups = []
    for note in notes:
        chord_pitches = _build_triad(note.pitch, scale, qualities)
        group = []
        for pitch in chord_pitches:
            group.append(NoteEvent(
                start=note.start,
                end=note.end,
                pitch=max(0, min(127, pitch)),
                velocity=note.velocity,
            ))
        chord_groups.append(group)

    return chord_groups


def detect_key(notes):
    """
    Detect the musical key using Krumhansl-Schmuckler algorithm.

    Args:
        notes: List of NoteEvent objects.

    Returns:
        Tuple of (root_pitch_class, mode) where root_pitch_class is 0-11
        (0=C, 1=C#, ..., 11=B) and mode is "major" or "minor".
    """
    if len(notes) < MIN_NOTES_FOR_KEY:
        # Not enough notes for reliable detection, default to C major
        return (0, "major")

    # Build duration-weighted pitch class histogram
    histogram = np.zeros(12)
    for note in notes:
        pc = note.pitch % 12
        duration = note.end - note.start
        histogram[pc] += max(duration, 0.01)

    # Normalize
    total = histogram.sum()
    if total == 0:
        return (0, "major")
    histogram = histogram / total

    # Correlate against all 24 key profiles (12 major + 12 minor)
    best_key = 0
    best_mode = "major"
    best_corr = -1

    for root in range(12):
        # Rotate profile to match this root
        major_rotated = np.roll(MAJOR_PROFILE, root)
        minor_rotated = np.roll(MINOR_PROFILE, root)

        # Pearson correlation
        major_corr = np.corrcoef(histogram, major_rotated)[0, 1]
        minor_corr = np.corrcoef(histogram, minor_rotated)[0, 1]

        if major_corr > best_corr:
            best_corr = major_corr
            best_key = root
            best_mode = "major"
        if minor_corr > best_corr:
            best_corr = minor_corr
            best_key = root
            best_mode = "minor"

    return (best_key, best_mode)


def _get_scale(root_pc, mode):
    """Get scale pitch classes for a given root and mode."""
    intervals = MAJOR_SCALE if mode == "major" else MINOR_SCALE
    return [(root_pc + interval) % 12 for interval in intervals]


def _build_triad(midi_pitch, scale, qualities):
    """
    Build a triad around a MIDI pitch based on the detected key.

    Returns list of MIDI pitches forming the chord.
    """
    pc = midi_pitch % 12

    # Find the nearest scale degree
    degree = _find_nearest_degree(pc, scale)

    # Get chord quality for this degree
    quality = qualities[degree]
    intervals = TRIAD_INTERVALS[quality]

    # Build chord pitches relative to the sung note as root
    chord_pitches = [midi_pitch + interval for interval in intervals]

    # Add octave doubling below for fullness (church organ resonance)
    if midi_pitch >= OCTAVE_DOUBLE_MIN:
        chord_pitches.append(midi_pitch - 12)

    # Clamp all pitches to valid MIDI range
    chord_pitches = [max(0, min(127, p)) for p in chord_pitches]

    return chord_pitches


def _find_nearest_degree(pitch_class, scale):
    """Find the nearest scale degree for a given pitch class."""
    # Exact match
    if pitch_class in scale:
        return scale.index(pitch_class)

    # Find nearest scale tone
    min_dist = 12
    nearest_degree = 0
    for i, scale_pc in enumerate(scale):
        dist = min(abs(pitch_class - scale_pc), 12 - abs(pitch_class - scale_pc))
        if dist < min_dist:
            min_dist = dist
            nearest_degree = i

    return nearest_degree
