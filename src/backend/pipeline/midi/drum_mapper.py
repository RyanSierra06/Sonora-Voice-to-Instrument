"""
Drum mapper — transforms detected note events into drum hits.

Two modes:
  1. Single drum: maps all notes to one percussion sound (rhythm only, pitch ignored)
  2. Full kit: maps pitch zones to different drum sounds dynamically
"""

from collections import namedtuple

NoteEvent = namedtuple("NoteEvent", ["start", "end", "pitch", "velocity"])

# General MIDI drum map (channel 10 note numbers)
DRUM_MAP = {
    "kick": 36,
    "bass_drum": 36,
    "snare": 38,
    "snare_rim": 37,
    "clap": 39,
    "hihat": 42,
    "hihat_closed": 42,
    "hihat_open": 46,
    "tom_low": 45,
    "tom_mid": 47,
    "tom_high": 50,
    "crash": 49,
    "ride": 51,
}

# Full kit zone definitions: (percentile_start, percentile_end, drum_midi_note)
# Zones divide the singer's pitch range into 5 equal bands
FULL_KIT_ZONES = [
    (0.0, 0.20, 36),   # Bass Drum
    (0.20, 0.40, 45),   # Tom Low
    (0.40, 0.60, 38),   # Snare
    (0.60, 0.80, 42),   # Hi-Hat (closed by default)
    (0.80, 1.01, 49),   # Crash Cymbal
]

# Hi-hat articulation thresholds (seconds)
HIHAT_CLOSED_MAX = 0.15   # Notes shorter than this → closed hi-hat
HIHAT_OPEN_MIN = 0.30     # Notes longer than this → open hi-hat


def map_drums(notes, drum_type):
    """
    Map detected notes to drum hits.

    Args:
        notes: List of NoteEvent or StyledNote objects from the pitch detector.
        drum_type: Either a drum name (e.g. "snare", "kick") for single drum mode,
                   or "full_kit" for pitch-mapped drum set.

    Returns:
        List of NoteEvent with pitch set to GM drum MIDI note numbers.
    """
    if drum_type == "full_kit":
        return _map_to_full_kit(notes)
    return _map_to_single_drum(notes, drum_type)


def _map_to_single_drum(notes, drum_name):
    """Map every note to a single drum sound, preserving rhythm and velocity."""
    drum_name_lower = drum_name.lower().replace(" ", "_").replace("-", "_")
    drum_pitch = DRUM_MAP.get(drum_name_lower, 38)  # default to snare

    hits = []
    for note in notes:
        hits.append(NoteEvent(
            start=note.start,
            end=note.end,
            pitch=drum_pitch,
            velocity=note.velocity,
        ))
    return hits


def _map_to_full_kit(notes):
    """Map notes to different drums based on relative pitch position."""
    if not notes:
        return []

    pitches = [n.pitch for n in notes]
    pitch_min = min(pitches)
    pitch_max = max(pitches)
    pitch_range = pitch_max - pitch_min

    # If all notes are the same pitch, default to snare
    if pitch_range == 0:
        return _map_to_single_drum(notes, "snare")

    hits = []
    for note in notes:
        # Compute percentile position in singer's range
        percentile = (note.pitch - pitch_min) / pitch_range

        # Find the matching zone
        drum_pitch = 38  # default snare
        for zone_start, zone_end, zone_drum in FULL_KIT_ZONES:
            if zone_start <= percentile < zone_end:
                drum_pitch = zone_drum
                break

        # Hi-hat articulation: short notes = closed, long notes = open
        if drum_pitch == 42:  # hi-hat zone
            duration = note.end - note.start
            if duration >= HIHAT_OPEN_MIN:
                drum_pitch = 46  # open hi-hat

        hits.append(NoteEvent(
            start=note.start,
            end=note.end,
            pitch=drum_pitch,
            velocity=note.velocity,
        ))

    return hits
