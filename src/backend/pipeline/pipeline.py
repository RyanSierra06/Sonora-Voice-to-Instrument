"""
Simplified voice-to-instrument pipeline.

4 stages: audio load → pitch detection → MIDI build → synthesis.
No vocal isolation, no post-FX, no note correction.
"""

import os
import subprocess
import tempfile
import time
import uuid

import librosa
import numpy as np
import soundfile as sf

from .pitch_detector import detect_notes, NoteEvent
from .midi.midi_builder import build_midi, build_drum_midi, build_chord_midi, save_midi
from .midi.drum_mapper import map_drums
from .midi.chord_builder import build_chords
from .audio.style_analyzer import analyze_style
from .synthesis.synthesizer import (
    synthesize_midi_to_wav, gate_to_original_envelope, _resolve_native_tool,
)
from .effects.instrument_fx import apply_instrument_fx
from .instruments import (
    resolve_soundfont, resolve_engine, resolve_instrument_file,
    resolve_plugin, resolve_plugin_state,
    resolve_wet_profile, resolve_fx,
)

# M7 (tri-tracker) model warmup (torchcrepe + torchfcpe, ~1-3s) is loaded lazily by
# convert_voice_to_instrument() — NOT at import time — so the fast, torch-free paths
# (`detect_only` for the note editor, and `render_from_notes`) don't pay that cold-start.
# Never raises — _warm_tri_tracker() catches all tracker-load failures internally.
from .pitch_detector.tri_tracker import warmup as _tri_tracker_warmup

_tri_tracker_warmed = False

# ffmpeg/ffprobe (used only to transcode non-WAV imports). Bare names on macOS/Linux
# resolved via PATH (unchanged); bundled *.exe on Windows (installed under <root>/bin).
FFMPEG_BIN = _resolve_native_tool("ffmpeg", "SONORA_FFMPEG")
FFPROBE_BIN = _resolve_native_tool("ffprobe", "SONORA_FFPROBE")


def _warm_tri_tracker():
    """Warm the tri-tracker models once per process (idempotent, best-effort)."""
    global _tri_tracker_warmed
    if not _tri_tracker_warmed:
        _tri_tracker_warmed = True
        _tri_tracker_warmup()

OUTPUT_DIR = os.path.join(
    os.path.dirname(os.path.dirname(os.path.abspath(__file__))),
    "output",
)

# output/ is per-job scratch space, not storage: every file a job writes is
# deleted the moment nothing can read it again — on success right after
# cli_convert copies the instrument WAV out, on failure before the exception
# leaves the pipeline, and (for crash orphans / pre-existing piles) by the
# age-gated sweep below. VTI_KEEP_OUTPUT=1 retains everything for debugging.
_STALE_JOB_FILE_AGE_S = 3600  # far longer than any job lives, so a sweep can
                              # never touch a concurrently running job's files


def _keep_output():
    return os.environ.get("VTI_KEEP_OUTPUT") == "1"


def _job_paths(job_id):
    """The three canonical scratch paths a job with this id may have written."""
    return (
        os.path.join(OUTPUT_DIR, f"{job_id}_original.wav"),
        os.path.join(OUTPUT_DIR, f"{job_id}.mid"),
        os.path.join(OUTPUT_DIR, f"{job_id}_instrument.wav"),
    )


def cleanup_job_files(*paths):
    """Best-effort removal of a job's scratch files (no-op under VTI_KEEP_OUTPUT=1)."""
    if _keep_output():
        return
    for p in paths:
        if not p:
            continue
        try:
            os.remove(p)
        except OSError:
            pass


def _sweep_stale_job_files():
    """Remove scratch files orphaned by a crash/kill (and legacy accumulation).

    The per-job cleanup can't run when the process dies mid-job, so each job
    start unlinks anything in output/ older than an hour. One scandir of a
    near-empty directory — microseconds."""
    if _keep_output():
        return
    cutoff = time.time() - _STALE_JOB_FILE_AGE_S
    try:
        entries = os.scandir(OUTPUT_DIR)
    except OSError:
        return
    with entries:
        for entry in entries:
            try:
                if entry.is_file() and entry.stat().st_mtime < cutoff:
                    os.remove(entry.path)
            except OSError:
                continue


def ensure_output_dir():
    os.makedirs(OUTPUT_DIR, exist_ok=True)
    _sweep_stale_job_files()


def _notes_to_dicts(notes, rendered_pitches=None):
    """Serialize NoteEvent/StyledNote objects to plain note dicts (seconds + MIDI).

    "pitch" is what the editor edits and what is actually heard: the RENDERED pitch
    (post key-snap / octave-fit) when `rendered_pitches` is supplied, else the raw
    detected pitch. "raw" is always the raw detected pitch — the voice path shifts
    the recording from `raw` to `pitch`, so it must be preserved even when a key snap
    moved the rendered pitch away from what was sung.
    """
    out = []
    for i, n in enumerate(notes):
        rendered = int(rendered_pitches[i]) if rendered_pitches is not None else int(n.pitch)
        out.append({
            "start": float(n.start),
            "end": float(n.end),
            "pitch": rendered,
            "velocity": int(n.velocity),
            "raw": int(n.pitch),
        })
    return out


def convert_voice_to_instrument(
    audio_path: str,
    sensitivity: float = 0.7,
    velocity_scale: float = 1.0,
    instrument: str = "Acoustic Grand Piano",
    key_root: int = -1,
    scale: str = "major",
) -> dict:
    """
    Convert voice audio to instrument audio.

    Steps:
        1. Convert to WAV if needed (ffmpeg)
        2. Detect notes (pyin + hysteresis)
        3. Build MIDI
        4. Synthesize to WAV (FluidSynth)

    Returns dict with paths, num_notes, duration, job_id.
    Raises ValueError if no notes detected.
    """
    ensure_output_dir()
    # Warm the tri-tracker models here (the full synth path) rather than at import, so
    # detect-only / render-from-notes stay fast.
    _warm_tri_tracker()
    job_id = uuid.uuid4().hex[:12]
    try:
        return _convert_job(job_id, audio_path, sensitivity, velocity_scale,
                            instrument, key_root, scale)
    except Exception:
        # A failed job's scratch files are never needed again — remove whatever
        # this job managed to write before the failure surfaced.
        cleanup_job_files(*_job_paths(job_id))
        raise


def _convert_job(job_id, audio_path, sensitivity, velocity_scale,
                 instrument, key_root, scale):
    """Body of convert_voice_to_instrument for one already-assigned job_id."""
    # Convert non-WAV to WAV via ffmpeg
    converted_tmp = None
    if not audio_path.lower().endswith(".wav"):
        probe = subprocess.run(
            [FFPROBE_BIN, "-v", "error", "-select_streams", "a",
             "-show_entries", "stream=codec_type", "-of", "csv=p=0", audio_path],
            capture_output=True, text=True,
        )
        if not probe.stdout.strip():
            raise ValueError(
                "The uploaded file does not contain an audio track. "
                "Please upload a file with audio."
            )

        converted_tmp = tempfile.NamedTemporaryFile(suffix=".wav", delete=False).name
        result = subprocess.run(
            [FFMPEG_BIN, "-y", "-loglevel", "error",
             "-i", audio_path, "-map", "0:a",
             "-acodec", "pcm_s16le", "-ar", "44100", "-ac", "1",
             converted_tmp],
            capture_output=True, text=True,
        )
        if result.returncode != 0:
            os.unlink(converted_tmp)
            raise ValueError(
                f"Failed to extract audio: {result.stderr[-300:]}"
            )
        audio_path = converted_tmp

    # Save original as WAV for playback
    original_path = os.path.join(OUTPUT_DIR, f"{job_id}_original.wav")
    y_raw, sr_raw = librosa.load(audio_path, sr=None)
    if converted_tmp:
        os.unlink(converted_tmp)
    sf.write(original_path, y_raw, sr_raw)

    # Detect notes from audio alone. The count is estimated internally; no
    # sidecar files or external hints are consulted.
    notes = detect_notes(
        audio_path=original_path,
        sensitivity=sensitivity,
    )

    # Raw-voice autotune: pitch-correct the actual voice to the chosen key/scale
    # (each note snapped to its nearest in-scale degree) instead of converting to
    # an instrument. Never silences — with no detected notes the voice is kept.
    if instrument == "autotune":
        from .voice.voice_autotune import autotune_to_scale
        from .midi.midi_builder import quantize_sequence_to_scale
        instrument_path = os.path.join(OUTPUT_DIR, f"{job_id}_instrument.wav")
        corrected = autotune_to_scale(y_raw, sr_raw, notes, key_root, scale) if notes else y_raw
        sf.write(instrument_path, corrected, sr_raw)
        # Rendered pitch = the scale-snapped target the voice was tuned to (or the raw
        # pitch when no key). The editor shows/edits these; raw stays the shift base.
        if notes and key_root is not None and key_root >= 0:
            rendered = quantize_sequence_to_scale([n.pitch for n in notes], key_root, scale)
        else:
            rendered = None
        return {
            "job_id": job_id,
            "original_path": original_path,
            "instrument_path": instrument_path,
            "num_notes": len(notes),
            "duration": len(y_raw) / float(sr_raw),
            "instrument": instrument,
            "notes": _notes_to_dicts(notes, rendered),
        }

    if not notes:
        # Unpitched / no-detected-notes input (claps, breath, noise): emit
        # silence at the original duration so the clip stays consistent with
        # the rest of the track and isn't re-tried on reload.
        instrument_path = os.path.join(OUTPUT_DIR, f"{job_id}_instrument.wav")
        silent = np.zeros_like(y_raw)
        sf.write(instrument_path, silent, sr_raw)
        return {
            "job_id": job_id,
            "original_path": original_path,
            "instrument_path": instrument_path,
            "num_notes": 0,
            "duration": len(y_raw) / float(sr_raw),
            "instrument": instrument,
            "notes": [],
        }

    # Analyze style (dynamics + articulation)
    styled_notes = analyze_style(notes, original_path)

    # Build MIDI — route based on instrument prefix
    if instrument.startswith("drum:"):
        drum_type = instrument[5:]
        # The trap kit reuses the proven 5-zone full-kit mapping; its distinct
        # sound comes purely from the trap SoundFont (resolved below). This keeps
        # drum_mapper.py untouched.
        if drum_type == "trap_kit":
            drum_type = "full_kit"
        drum_hits = map_drums(notes, drum_type)
        instrument_midi = build_drum_midi(drum_hits, velocity_scale=velocity_scale)
    elif instrument.startswith("chord:"):
        gm_instrument = instrument[6:]
        chord_groups = build_chords(styled_notes)
        instrument_midi = build_chord_midi(
            chord_groups,
            instrument=gm_instrument,
            velocity_scale=velocity_scale,
            key_root=key_root,
            scale=scale,
        )
    else:
        instrument_midi = build_midi(
            styled_notes,
            instrument=instrument,
            velocity_scale=velocity_scale,
            key_root=key_root,
            scale=scale,
        )

    midi_path = os.path.join(OUTPUT_DIR, f"{job_id}.mid")
    save_midi(instrument_midi, midi_path)

    # Synthesize MIDI to WAV using the engine registered for this instrument:
    # high-quality SFZ multisamples via sfizz, or the SoundFont/FluidSynth path
    # for drums and as a graceful fallback (see instruments/resolvers.py).
    instrument_path = os.path.join(OUTPUT_DIR, f"{job_id}_instrument.wav")
    synthesize_midi_to_wav(
        midi_path,
        instrument_path,
        engine=resolve_engine(instrument),
        soundfont_path=resolve_soundfont(instrument),
        instrument_file=resolve_instrument_file(instrument),
        plugin=resolve_plugin(instrument),
        state=resolve_plugin_state(instrument),
    )

    # Remove lingering synth tails during long rests only, using the clip's own
    # note pace to decide what counts as "long" — short intra-phrase gaps are
    # left untouched so fast phrases aren't clipped.
    gate_to_original_envelope(
        synth_wav_path=instrument_path,
        original_wav_path=original_path,
        output_wav_path=instrument_path,
        note_starts=[n.start for n in styled_notes],
        note_releases=[n.release_time for n in styled_notes],
    )

    # Bake the instrument's "wet" treatment in last (after gating the dry tails),
    # so notes ring out into the rests via a musical reverb tail rather than dry
    # synth sustain — the resonant, production-ready feel. VTI_DRY=1 bypasses.
    apply_instrument_fx(
        input_path=instrument_path,
        output_path=instrument_path,
        profile=resolve_wet_profile(instrument),
        fx=resolve_fx(instrument),
    )

    duration = instrument_midi.get_end_time()

    # The rendered pitch the editor should show/edit is what build_midi actually
    # emitted (post key-snap + octave-fit). For the melodic path that's one MIDI note
    # per input note, in order, so we can read them back directly. Drum/chord builders
    # re-map or regroup notes, so we fall back to the detected pitch there.
    rendered = None
    if not instrument.startswith("drum:") and not instrument.startswith("chord:"):
        if instrument_midi.instruments and \
           len(instrument_midi.instruments[0].notes) == len(notes):
            rendered = [n.pitch for n in instrument_midi.instruments[0].notes]

    return {
        "original_path": original_path,
        "instrument_path": instrument_path,
        "midi_path": midi_path,
        "num_notes": len(notes),
        "duration": round(duration, 2),
        "job_id": job_id,
        "instrument": instrument.split(":", 1)[-1] if ":" in instrument else instrument,
        "notes": _notes_to_dicts(notes, rendered),
    }


def detect_only(audio_path: str, sensitivity: float = 0.7,
                instrument: str = "", key_root: int = -1, scale: str = "major") -> list:
    """Detect notes from a voice WAV WITHOUT synthesizing anything.

    Used by the per-note editor to populate a clip's note list when it has none yet
    (legacy converted clips, or a raw voice clip opened in the editor). When an
    instrument/key is supplied we also compute the RENDERED pitch (what the clip's
    current audio actually plays) by reusing build_midi's in-memory pitch logic — no
    synthesis — so the editor's bars match what is heard even on a keyed clip.
    Returns note dicts {start, end, pitch (rendered), raw, velocity} (seconds / MIDI).
    """
    ensure_output_dir()
    # fast_pitch reads per-note pitch from the full-clip contour (no per-segment pyin)
    # so the editor's analysis is quick; segmentation/count match the conversion path.
    notes = detect_notes(audio_path=audio_path, sensitivity=sensitivity, fast_pitch=True)
    if not notes:
        return []

    rendered = None
    if instrument and instrument != "autotune" \
       and not instrument.startswith("drum:") and not instrument.startswith("chord:"):
        # Melodic instrument: read back the pitches build_midi would emit (post
        # snap + octave-fit). Building a PrettyMIDI object is cheap (no audio).
        midi = build_midi(notes, instrument=instrument, key_root=key_root, scale=scale)
        if midi.instruments and len(midi.instruments[0].notes) == len(notes):
            rendered = [n.pitch for n in midi.instruments[0].notes]
    elif key_root is not None and key_root >= 0:
        # Voice/autotune (or unspecified) with a key: rendered = scale-snapped targets.
        from .midi.midi_builder import quantize_sequence_to_scale
        rendered = quantize_sequence_to_scale([n.pitch for n in notes], key_root, scale)

    return _notes_to_dicts(notes, rendered)


def render_from_notes(
    audio_path: str,
    notes_in: list,
    instrument: str = "Acoustic Grand Piano",
    velocity_scale: float = 1.0,
) -> dict:
    """Render audio from an EXPLICIT note list, skipping detection.

    The per-note editor has already chosen each pitch, so pitches are
    AUTHORITATIVE — we pass key_root=-1 (no scale snapping) for instruments and
    shift the voice to the explicit targets directly. The original audio at
    `audio_path` is still needed: voice clips pitch-shift its segments, and
    instrument clips re-measure release/sustain from it (style is pitch-agnostic).

    notes_in: list of dicts {start, end, pitch, velocity} (seconds / MIDI).
    Returns the same dict shape as convert_voice_to_instrument (incl. "notes").
    """
    ensure_output_dir()
    job_id = uuid.uuid4().hex[:12]
    try:
        return _render_from_notes_job(job_id, audio_path, notes_in,
                                      instrument, velocity_scale)
    except Exception:
        # A failed job's scratch files are never needed again — remove whatever
        # this job managed to write before the failure surfaced.
        cleanup_job_files(*_job_paths(job_id))
        raise


def _render_from_notes_job(job_id, audio_path, notes_in, instrument, velocity_scale):
    """Body of render_from_notes for one already-assigned job_id."""
    y_raw, sr_raw = librosa.load(audio_path, sr=None)
    original_path = os.path.join(OUTPUT_DIR, f"{job_id}_original.wav")
    sf.write(original_path, y_raw, sr_raw)

    # Rebuild NoteEvents from the explicit list, in time order. Each note carries a
    # target pitch ("pitch") and the raw detected pitch ("raw", defaulting to the
    # target). Instruments render the target directly; the voice path shifts the raw
    # recording by (target - raw), so it needs both.
    notes_sorted = sorted(notes_in, key=lambda d: float(d["start"]))
    notes = [
        NoteEvent(
            start=float(d["start"]),
            end=float(d["end"]),
            pitch=int(d["pitch"]),
            velocity=int(d.get("velocity", 90)),
        )
        for d in notes_sorted
    ]

    instrument_path = os.path.join(OUTPUT_DIR, f"{job_id}_instrument.wav")

    # Voice path: shift each note's audio from its raw detected pitch to its target.
    if instrument == "autotune":
        from .voice.voice_autotune import retune_to_targets
        # Build NoteEvents on the RAW pitch so the shift is (target - raw).
        from_notes = [
            NoteEvent(
                start=float(d["start"]),
                end=float(d["end"]),
                pitch=int(d.get("raw", d["pitch"])),
                velocity=int(d.get("velocity", 90)),
            )
            for d in notes_sorted
        ]
        targets = [int(d["pitch"]) for d in notes_sorted]
        corrected = (
            retune_to_targets(y_raw, sr_raw, from_notes, targets)
            if from_notes else y_raw
        )
        sf.write(instrument_path, corrected, sr_raw)
        return {
            "job_id": job_id,
            "original_path": original_path,
            "instrument_path": instrument_path,
            "num_notes": len(notes),
            "duration": len(y_raw) / float(sr_raw),
            "instrument": instrument,
            "notes": _notes_to_dicts(notes),
        }

    if not notes:
        silent = np.zeros_like(y_raw)
        sf.write(instrument_path, silent, sr_raw)
        return {
            "job_id": job_id,
            "original_path": original_path,
            "instrument_path": instrument_path,
            "num_notes": 0,
            "duration": len(y_raw) / float(sr_raw),
            "instrument": instrument,
            "notes": [],
        }

    styled_notes = analyze_style(notes, original_path)

    # Authoritative pitches — key_root=-1 so the editor's exact pitches render.
    if instrument.startswith("drum:"):
        drum_type = instrument[5:]
        if drum_type == "trap_kit":
            drum_type = "full_kit"
        drum_hits = map_drums(notes, drum_type)
        instrument_midi = build_drum_midi(drum_hits, velocity_scale=velocity_scale)
    elif instrument.startswith("chord:"):
        gm_instrument = instrument[6:]
        chord_groups = build_chords(styled_notes)
        instrument_midi = build_chord_midi(
            chord_groups, instrument=gm_instrument,
            velocity_scale=velocity_scale, key_root=-1,
        )
    else:
        instrument_midi = build_midi(
            styled_notes, instrument=instrument,
            velocity_scale=velocity_scale, key_root=-1,
        )

    midi_path = os.path.join(OUTPUT_DIR, f"{job_id}.mid")
    save_midi(instrument_midi, midi_path)

    synthesize_midi_to_wav(
        midi_path,
        instrument_path,
        engine=resolve_engine(instrument),
        soundfont_path=resolve_soundfont(instrument),
        instrument_file=resolve_instrument_file(instrument),
        plugin=resolve_plugin(instrument),
        state=resolve_plugin_state(instrument),
    )

    gate_to_original_envelope(
        synth_wav_path=instrument_path,
        original_wav_path=original_path,
        output_wav_path=instrument_path,
        note_starts=[n.start for n in styled_notes],
        note_releases=[n.release_time for n in styled_notes],
    )

    apply_instrument_fx(
        input_path=instrument_path,
        output_path=instrument_path,
        profile=resolve_wet_profile(instrument),
        fx=resolve_fx(instrument),
    )

    return {
        "original_path": original_path,
        "instrument_path": instrument_path,
        "midi_path": midi_path,
        "num_notes": len(notes),
        "duration": round(instrument_midi.get_end_time(), 2),
        "job_id": job_id,
        "instrument": instrument.split(":", 1)[-1] if ":" in instrument else instrument,
        "notes": _notes_to_dicts(notes),
    }
