"""
Count-anchored note detector.

Architecture:
    Stage A - Count estimation. Estimates how many notes are in the audio from
              the onset-strength envelope distribution. Takes audio only; no
              ground-truth lookup of any kind.
    Stage B - Count-anchored segmentation. Given a target note count N, picks
              exactly N onsets via rank-and-pick on the onset-strength envelope.
    Stage C - Tuner-style pitch per segment. For each segment, runs pYIN on the
              central window and reports the voiced-probability-weighted median
              pitch (the same technique a tuning app uses).

Public API:
    NoteEvent(start, end, pitch, velocity) - namedtuple consumed by midi_builder.
    detect_notes(audio_path, sensitivity=0.7) -> List[NoteEvent]

`sensitivity` is kept for backward compatibility but is now a no-op; the new
detector has no hysteresis state machine to tune.
"""

from .params import (
    FMAX,
    FMIN,
    FRAME_DURATION,
    HOP_LENGTH,
    HPSS_PERC_ENERGY_MIN,
    MIN_NOTE_SPACING_MS,
    NoteEvent,
    RMS_FRAME,
    RMS_HOP,
    SAMPLE_RATE,
)
from .vocal_features import (
    _cepstral_rearticulation_onsets,
    _detect_vibrato_regions,
    _hpss_split,
)
from .clip_features import ClipFeatures
from .count_ensemble import estimate_count_signals
from .detector import detect_notes
