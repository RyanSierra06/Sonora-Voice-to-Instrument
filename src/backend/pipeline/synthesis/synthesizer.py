import os
import subprocess

import numpy as np
import soundfile as sf
import librosa
from scipy.ndimage import uniform_filter1d

from ..audio.audio_load_cache import load_audio
from ..audio.style_analyzer import (
    SR as ANALYZER_SR,
    HOP_LENGTH as ANALYZER_HOP,
    NOISE_FLOOR_MULT,
    NOISE_FLOOR_PERCENTILE,
)

# repo root = two levels above src/backend (this file is src/backend/pipeline/synthesis/…).
_REPO_ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.dirname(
    os.path.dirname(os.path.abspath(__file__))))))

# On Windows the render engines and native helpers carry the .exe suffix; on
# macOS/Linux they don't. Keeping this empty on non-Windows preserves the exact
# POSIX paths/behavior.
_EXE_SUFFIX = ".exe" if os.name == "nt" else ""


def _resolve_native_tool(name, env_var):
    """Resolve a native helper executable invoked as a subprocess (fluidsynth,
    ffmpeg, …). Order: explicit env override → bundled copy under <repo root>/bin/
    (both installers ship fluidsynth/ffmpeg there) → bare name on PATH.

    The bundled copies are what make a fresh machine work — no Homebrew, no
    system tools. A bare dev checkout without them still resolves via PATH,
    identical to the previous behavior.
    """
    override = os.environ.get(env_var)
    if override and os.path.exists(override):
        return override
    bundled = os.path.join(_REPO_ROOT, "bin", name + _EXE_SUFFIX)
    if os.path.exists(bundled):
        return bundled
    return name + _EXE_SUFFIX  # rely on PATH


DEFAULT_SOUNDFONT = os.path.join(
    _REPO_ROOT,
    "resources",
    "soundfonts",
    "FluidR3_GM.sf2",
)

# sfizz_render CLI (built by scripts/mac/setup_engine.sh) for high-quality SFZ instruments.
SFIZZ_RENDER_BIN = os.path.join(
    os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__)))),
    "bin",
    "sfizz_render" + _EXE_SUFFIX,
)

# vst_render CLI (built alongside the app, see CMakeLists.txt) — headless VST3 host.
VST_RENDER_BIN = os.path.join(
    os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__)))),
    "bin",
    "vst_render" + _EXE_SUFFIX,
)

# FluidSynth CLI (the SF2 fallback synth). Bare "fluidsynth" on macOS/Linux; a
# bundled fluidsynth.exe on Windows (installed under <repo root>/bin).
FLUIDSYNTH_BIN = _resolve_native_tool("fluidsynth", "SONORA_FLUIDSYNTH")

# Rest-suppression constants. The decision is keyed on the *inter-note gap*
# (next onset − this note's release), not on the onset spacing — onset spacing
# scales with note length, so on slow clips of long notes it explodes and no
# real rest ever clears it. The per-clip threshold below is bounded so it can't
# blow up that way, while staying adaptive within a perceptual window.
REST_MULT = 1.5              # gap must exceed this multiple of the clip's note pace
REST_FLOOR_SEC = 0.20        # perceptual rest floor: fast-run gaps stay below it
REST_CEIL_SEC = 0.35         # hard cap: real rests on slow/long-note clips clear it
GAP_SILENCE_FRACTION = 0.6   # a gap counts as a rest only if ≥ this fraction is silent
RING_CAP_SEC = 0.35          # max natural-ring lead-in before fading
FADE_CAP_SEC = 0.25          # max raised-cosine fade length


def synthesize_midi_to_wav(
    midi_path: str,
    output_wav_path: str,
    soundfont_path: str = DEFAULT_SOUNDFONT,
    sample_rate: int = 44100,
    engine: str = "sf2",
    instrument_file: str = None,
    plugin: str = None,
    state: str = None,
) -> str:
    """
    Render a MIDI file to WAV.

    engine="vst": render through a VST3 plugin (``bin/vst_render``) given a
    ``plugin`` (.vst3) and optional ``state`` preset. engine="sfz": render through
    sfizz (``bin/sfizz_render``) using the multisampled ``instrument_file`` (.sfz).
    engine="sf2" (default): render through the FluidSynth CLI using
    ``soundfont_path``.

    The engines degrade gracefully: a failed/missing VST falls through to the SFZ
    attempt, which in turn falls through to the FluidSynth/SF2 path, so synthesis
    never crashes (provided the instrument's fallback fields are populated).

    Returns the path to the generated WAV file.
    """
    if not os.path.exists(midi_path):
        raise FileNotFoundError(f"MIDI file not found at {midi_path}")

    if engine == "vst" and plugin and os.path.exists(VST_RENDER_BIN) \
            and os.path.exists(plugin):
        try:
            return _synthesize_vst(midi_path, output_wav_path, plugin, state, sample_rate)
        except Exception:
            # Any VST failure -> fall through to the SFZ/SF2 paths below.
            pass

    if instrument_file and os.path.exists(SFIZZ_RENDER_BIN) \
            and os.path.exists(instrument_file):
        try:
            return _synthesize_sfz(midi_path, output_wav_path, instrument_file, sample_rate)
        except Exception:
            # Any sfizz failure -> fall through to the SF2/FluidSynth path below.
            pass

    return _synthesize_sf2(midi_path, output_wav_path, soundfont_path, sample_rate)


def _synthesize_vst(midi_path, output_wav_path, plugin, state, sample_rate):
    """Render via vst_render (headless VST3 host)."""
    cmd = [
        VST_RENDER_BIN,
        "--vst", plugin,
        "--midi", midi_path,
        "--wav", output_wav_path,
        "-s", str(sample_rate),
    ]
    if state and os.path.exists(state):
        cmd[3:3] = ["--state", state]
    subprocess.run(cmd, capture_output=True, text=True, timeout=120)
    if not os.path.exists(output_wav_path) or os.path.getsize(output_wav_path) < 1024:
        raise RuntimeError(f"vst_render produced no output for {plugin}")
    return output_wav_path


def _synthesize_sfz(midi_path, output_wav_path, instrument_file, sample_rate):
    """Render via sfizz_render (high-quality SFZ multisample)."""
    cmd = [
        SFIZZ_RENDER_BIN,
        "--sfz", instrument_file,
        "--midi", midi_path,
        "--wav", output_wav_path,
        "-s", str(sample_rate),
        "--use-eot",
    ]
    subprocess.run(cmd, capture_output=True, text=True, timeout=120)
    if not os.path.exists(output_wav_path) or os.path.getsize(output_wav_path) < 1024:
        raise RuntimeError(f"sfizz_render produced no output for {instrument_file}")
    return output_wav_path


def _synthesize_sf2(
    midi_path: str,
    output_wav_path: str,
    soundfont_path: str = DEFAULT_SOUNDFONT,
    sample_rate: int = 44100,
) -> str:
    """
    Render a MIDI file to WAV using FluidSynth CLI.

    Returns the path to the generated WAV file.

    Raises:
        FileNotFoundError: If soundfont or MIDI file not found.
        RuntimeError: If synthesis fails.
    """
    if not os.path.exists(soundfont_path):
        raise FileNotFoundError(
            f"SoundFont not found at {soundfont_path}. "
            "Download FluidR3_GM.sf2 and place it in the soundfonts/ directory. "
            "Run: bash scripts/mac/setup_soundfont.sh"
        )

    if not os.path.exists(midi_path):
        raise FileNotFoundError(f"MIDI file not found at {midi_path}")

    # Use FluidSynth CLI directly for reliable rendering
    # -ni = non-interactive, -F = fast render to file, -T wav, -O s16
    cmd = [
        FLUIDSYNTH_BIN,
        "-ni",                    # Non-interactive mode
        "-F", output_wav_path,    # Output file
        "-T", "wav",              # WAV format
        "-r", str(sample_rate),   # Sample rate
        soundfont_path,           # SoundFont
        midi_path,                # MIDI input
    ]

    result = subprocess.run(cmd, capture_output=True, text=True, timeout=60)

    if not os.path.exists(output_wav_path):
        raise RuntimeError(
            f"FluidSynth synthesis failed. stderr: {result.stderr}"
        )

    return output_wav_path


def gate_to_original_envelope(
    synth_wav_path: str,
    original_wav_path: str,
    output_wav_path: str,
    note_starts=None,
    note_releases=None,
    residual_db: float = -70.0,
) -> str:
    """
    Remove lingering synth tails during *rests between notes* only, while leaving
    notes and short legato/fast joins completely untouched.

    Default gain is 1.0 everywhere (the synth and its natural ring play as-is).
    The decision is keyed on the **inter-note gap** — the time from one note's
    measured release to the next note's onset — not on a scan of every RMS
    valley. This means within-note dips (vibrato/breath) are never touched, and
    the threshold doesn't inflate on clips of long sustained notes the way an
    onset-spacing threshold does.

    A gap is treated as a rest when both:
      * its duration ≥ t_rest, where
        t_rest = clip(REST_MULT * median(inter-onset interval),
                      REST_FLOOR_SEC, REST_CEIL_SEC); and
      * the original is predominantly silent across the gap
        (≥ GAP_SILENCE_FRACTION of frames below the per-clip silence floor) —
        so a legato note the detector happened to split is left ringing.

    For each rest the note rings to a natural conclusion (RING_CAP_SEC lead-in),
    then a raised-cosine fade brings the gain down to `residual_db` for the rest
    of the gap. The trailing tail after the final note is faded the same way.

    Files are time-aligned (both start at t=0). Output keeps the synth wav's
    sample rate and length.
    """
    if not os.path.exists(synth_wav_path):
        raise FileNotFoundError(synth_wav_path)
    if not os.path.exists(original_wav_path):
        raise FileNotFoundError(original_wav_path)

    synth, synth_sr = sf.read(synth_wav_path, always_2d=False)
    y_orig, _ = load_audio(original_wav_path, sr=ANALYZER_SR, mono=True)
    rms = librosa.feature.rms(y=y_orig, hop_length=ANALYZER_HOP)[0]
    if rms.size == 0:
        sf.write(output_wav_path, synth, synth_sr)
        return output_wav_path

    # ~10 ms light smoothing on the RMS to suppress frame-level jitter while
    # preserving attack/release shapes (frame ≈ 5.8 ms, so size=2 → ~12 ms).
    rms_smoothed = uniform_filter1d(rms.astype(np.float32), size=2, mode="nearest")
    n_frames = len(rms_smoothed)
    frame_dur_sec = ANALYZER_HOP / ANALYZER_SR
    clip_dur_sec = n_frames * frame_dur_sec

    # Per-clip silence model (same as the analyzer's note-off detection).
    noise_floor = max(1e-5, float(np.percentile(rms_smoothed, NOISE_FLOOR_PERCENTILE)))
    silence_threshold = noise_floor * NOISE_FLOOR_MULT
    silent = rms_smoothed < silence_threshold

    # Per-clip rest threshold, bounded so long-note clips don't inflate it.
    note_pace = None
    if note_starts is not None and len(note_starts) >= 2:
        iois = np.diff(np.sort(np.asarray(note_starts, dtype=np.float64)))
        iois = iois[iois > 0]
        if iois.size:
            note_pace = float(np.median(iois))
    t_rest_sec = REST_FLOOR_SEC if note_pace is None else float(
        np.clip(REST_MULT * note_pace, REST_FLOOR_SEC, REST_CEIL_SEC)
    )

    residual_lin = 10.0 ** (residual_db / 20.0)

    # Default gain 1.0 everywhere; carve out only inter-note rests.
    gate_env = np.ones(n_frames, dtype=np.float32)

    # Build the inter-note gaps (release_i → start_{i+1}); the trailing region
    # after the final release runs to the end of the clip so the last tail fades.
    gaps = []  # (gap_start_sec, gap_end_sec)
    if note_starts is not None and note_releases is not None and len(note_starts) >= 1:
        starts = list(note_starts)
        releases = list(note_releases)
        for k in range(len(starts) - 1):
            gaps.append((releases[k], starts[k + 1]))
        gaps.append((releases[-1], clip_dur_sec))

    for gap_start, gap_end in gaps:
        i = max(0, int(round(gap_start / frame_dur_sec)))
        j = min(n_frames, int(round(gap_end / frame_dur_sec)))
        gap_len = j - i
        if gap_len <= 0:
            continue
        gap_dur = gap_len * frame_dur_sec
        if gap_dur < t_rest_sec:
            continue
        # Silence verification: skip if the original isn't mostly silent here
        # (e.g. a legato note the detector split — leave it ringing).
        if float(np.mean(silent[i:j])) < GAP_SILENCE_FRACTION:
            continue

        # Natural ring lead-in, raised-cosine fade, then hold residual.
        ring = min(RING_CAP_SEC, 0.4 * gap_dur)
        fade = min(FADE_CAP_SEC, 0.35 * gap_dur)
        ring_frames = min(int(round(ring / frame_dur_sec)), gap_len)
        fade_frames = max(1, int(round(fade / frame_dur_sec)))
        fade_frames = min(fade_frames, gap_len - ring_frames)

        # Lead-in stays at 1.0 (already initialized). Raised-cosine fade.
        if fade_frames > 0:
            ramp = 0.5 * (1.0 + np.cos(np.linspace(0.0, np.pi, fade_frames)))
            fade_vals = residual_lin + (1.0 - residual_lin) * ramp
            fs = i + ring_frames
            gate_env[fs:fs + fade_frames] = fade_vals.astype(np.float32)
        # Hold residual for the remainder of the gap.
        hold_start = i + ring_frames + fade_frames
        if hold_start < j:
            gate_env[hold_start:j] = residual_lin

    # Tiny smoothing to soften any frame-edge stepping in the gain curve.
    gate_env = uniform_filter1d(gate_env, size=2, mode="nearest")

    # Upsample to synth sample rate via per-frame repetition.
    frame_dur_samples = int(round(ANALYZER_HOP * synth_sr / ANALYZER_SR))
    if frame_dur_samples < 1:
        frame_dur_samples = 1
    gate = np.repeat(gate_env, frame_dur_samples)

    n_samples = synth.shape[0] if synth.ndim > 1 else len(synth)
    if len(gate) < n_samples:
        # Past the analyzed envelope (trailing synth tail) → hold residual so
        # the clip doesn't ring out forever.
        gate = np.concatenate(
            [gate, np.full(n_samples - len(gate), residual_lin, dtype=np.float32)]
        )
    else:
        gate = gate[:n_samples]

    if synth.ndim == 2:
        gated = synth * gate[:, np.newaxis]
    else:
        gated = synth * gate

    sf.write(output_wav_path, gated, synth_sr)
    return output_wav_path
