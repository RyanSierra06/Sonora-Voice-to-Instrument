"""
Style analyzer — measures musical expression (dynamics + articulation) from audio.

Runs after note detection, before MIDI building. Does not modify notes —
only adds style metadata (release time, sustain ratio, dynamic velocity) for
the MIDI builder and the post-synth envelope gate.

Design principle: faithfully mirror the original recording. Per-clip-adaptive
thresholds (no fixed floors); the singer's actual release determines the
MIDI note-off.
"""

from collections import namedtuple

import librosa
import numpy as np

from .audio_load_cache import load_audio

SR = 22050
HOP_LENGTH = 128
FRAME_DURATION = HOP_LENGTH / SR  # ~5.8 ms

# Per-note release detection: a frame counts as "still sounding" if its RMS is
# at least max(noise_floor * NOISE_FLOOR_MULT, note_peak * PEAK_FRACTION).
# Both quantities are derived from this clip alone.
NOISE_FLOOR_PERCENTILE = 10.0
NOISE_FLOOR_MULT = 2.0
PEAK_FRACTION = 0.15
RELEASE_HOLD_FRAMES = 3       # ~17 ms: ignore brief vibrato dips below threshold
MIN_SUSTAIN_SEC = 0.030       # never collapse a detected note shorter than this
MIN_FRAMES_FOR_ANALYSIS = 4

StyledNote = namedtuple("StyledNote", [
    "start", "end", "pitch", "velocity",
    "sustain_ratio",      # measured fraction of detected duration that was active
    "release_time",       # absolute seconds — true MIDI note-off
    "dynamic_velocity",   # passthrough of original velocity (faithful dynamics)
])


def analyze_style(notes, audio_path):
    """
    Analyze musical style from audio and annotate notes.

    Dynamics: passed through unchanged from the original velocity.
    Articulation: per-note release time measured from the RMS envelope using
    a per-clip-adaptive threshold (noise floor + per-note peak).

    Returns: list of StyledNote in the same order as input.
    """
    if not notes:
        return []

    y, _ = load_audio(audio_path, sr=SR, mono=True)
    rms = librosa.feature.rms(y=y, hop_length=HOP_LENGTH)[0]
    noise_floor = max(1e-5, float(np.percentile(rms, NOISE_FLOOR_PERCENTILE)))

    release_times, sustain_ratios = _measure_release(notes, rms, noise_floor)

    return [
        StyledNote(n.start, n.end, n.pitch, n.velocity,
                   sustain_ratios[i], release_times[i], n.velocity)
        for i, n in enumerate(notes)
    ]


def compute_envelope(audio_path):
    """
    Per-clip RMS envelope + noise floor, in the same units the analyzer uses.

    Returned so the post-synth gate can reuse the same threshold model
    without recomputing anything.
    """
    y, _ = load_audio(audio_path, sr=SR, mono=True)
    rms = librosa.feature.rms(y=y, hop_length=HOP_LENGTH)[0]
    noise_floor = max(1e-5, float(np.percentile(rms, NOISE_FLOOR_PERCENTILE)))
    return {
        "rms": rms,
        "noise_floor": noise_floor,
        "sr": SR,
        "hop_length": HOP_LENGTH,
    }


def _measure_release(notes, rms, noise_floor):
    """
    For each note, find the last frame whose RMS holds above
    max(noise_floor * NOISE_FLOOR_MULT, note_peak * PEAK_FRACTION).

    Returns (release_times_seconds, sustain_ratios).
    """
    release_times = []
    ratios = []

    for note in notes:
        start_frame = int(note.start * SR / HOP_LENGTH)
        end_frame = int(note.end * SR / HOP_LENGTH)
        start_frame = max(0, min(start_frame, len(rms) - 1))
        end_frame = max(start_frame + 1, min(end_frame, len(rms)))

        note_rms = rms[start_frame:end_frame]
        total_frames = len(note_rms)

        if total_frames < MIN_FRAMES_FOR_ANALYSIS:
            release_times.append(note.end)
            ratios.append(1.0)
            continue

        peak = float(np.max(note_rms))
        if peak <= 0:
            release_times.append(note.end)
            ratios.append(1.0)
            continue

        threshold = max(noise_floor * NOISE_FLOOR_MULT, peak * PEAK_FRACTION)
        active = note_rms >= threshold

        # Walk from the end backward; allow brief dips up to RELEASE_HOLD_FRAMES.
        last_active = -1
        run = 0
        for i in range(total_frames - 1, -1, -1):
            if active[i]:
                last_active = i
                break
            run += 1
            if run > RELEASE_HOLD_FRAMES:
                # nothing active in the tail beyond the hold
                pass

        if last_active < 0:
            # Nothing crossed threshold (very quiet note): keep the original
            # detected end so we don't collapse it to zero.
            release_times.append(note.end)
            ratios.append(1.0)
            continue

        release_sec = note.start + (last_active + 1) * FRAME_DURATION
        # Guard: never produce a note shorter than MIN_SUSTAIN_SEC
        release_sec = max(release_sec, note.start + MIN_SUSTAIN_SEC)
        # Guard: never extend past the detected segment end
        release_sec = min(release_sec, note.end)

        release_times.append(release_sec)
        ratios.append(round((release_sec - note.start) / max(1e-9, note.end - note.start), 3))

    return release_times, ratios
