"""
Per-instrument "wet" post-FX stage.

Renders come out of sfizz/FluidSynth bone dry. This module bakes a tasteful,
per-instrument space/resonance treatment into the rendered clip so every sound
arrives produced and wet rather than dry — a lush hall on pads/strings, a warm
plate + chorus on electric pianos, a tight low-end-only pass on 808s, etc.

It runs in ``pipeline`` *after* ``gate_to_original_envelope`` so the dry
synth tails are first removed in rests, then a musical reverb tail is added back —
notes ring out naturally into the rests, which is the resonant feel we want.

Design notes
------------
* Built on ``pedalboard`` (Spotify), already in the venv. If it's somehow
  missing, a dependency-free Schroeder reverb + soft limiter keeps the wetness
  working (degrades gracefully, never crashes the pipeline).
* The C++ side (``VoiceToInstrument::readWav``) downmixes to mono, so we process
  in mono — stereo width would just be summed away. The reverb *tail* (not width)
  is what delivers the resonance, and it survives the downmix intact.
* ``VTI_DRY=1`` bypasses the whole stage (A/B + debugging), matching the
  project's ``VTI_*`` env-flag convention.

Public API: ``apply_instrument_fx(input_path, output_path, profile, fx)``.
Profiles and fx names are resolved from ``instruments.resolvers`` per instrument.
"""

import os
import shutil

import numpy as np
import soundfile as sf

try:
    import pedalboard as _pb
    _HAVE_PB = True
except Exception:  # pragma: no cover - pedalboard ships in the venv
    _HAVE_PB = False


def _dry_disabled() -> bool:
    """True when VTI_DRY is set truthy — skip all post-FX (debug / A-B)."""
    return os.environ.get("VTI_DRY", "") not in ("", "0", "false", "False")


# ---------------------------------------------------------------------------
# Profile chains. Each entry: name -> callable() -> list[pedalboard plugin].
# Chains are rebuilt per clip (cheap, and keeps reverb state per-clip clean).
# Reverb: room_size/damping/wet_level/dry_level/width in [0,1].
# ---------------------------------------------------------------------------
def _profile_chains():
    pb = _pb
    Rev = pb.Reverb
    Lim = lambda: pb.Limiter(threshold_db=-1.0)
    return {
        # Acoustic pianos — short, natural room; just enough air.
        "keys_grand": lambda: [
            pb.HighShelfFilter(cutoff_frequency_hz=9000.0, gain_db=-1.0),
            Rev(room_size=0.35, damping=0.45, wet_level=0.14, dry_level=0.92, width=1.0),
            Lim(),
        ],
        # Felt/muted piano — darker and softer, a touch more space.
        "keys_felt": lambda: [
            pb.HighShelfFilter(cutoff_frequency_hz=5500.0, gain_db=-4.0),
            pb.LowShelfFilter(cutoff_frequency_hz=250.0, gain_db=1.5),
            Rev(room_size=0.42, damping=0.55, wet_level=0.20, dry_level=0.9, width=1.0),
            Lim(),
        ],
        # Electric pianos (Rhodes/Wurli/neo-soul) — warm plate + subtle chorus.
        "ep_warm": lambda: [
            pb.Chorus(rate_hz=0.8, depth=0.18, centre_delay_ms=8.0, feedback=0.0, mix=0.22),
            pb.LowShelfFilter(cutoff_frequency_hz=250.0, gain_db=2.0),
            pb.HighShelfFilter(cutoff_frequency_hz=8000.0, gain_db=-1.5),
            Rev(room_size=0.32, damping=0.5, wet_level=0.20, dry_level=0.9, width=1.0),
            Lim(),
        ],
        # Lush analog pads — big, slow, wide space.
        "pad_lush": lambda: [
            pb.Chorus(rate_hz=0.4, depth=0.3, centre_delay_ms=12.0, feedback=0.0, mix=0.3),
            pb.LowShelfFilter(cutoff_frequency_hz=200.0, gain_db=2.0),
            Rev(room_size=0.85, damping=0.35, wet_level=0.42, dry_level=0.7, width=1.0),
            Lim(),
        ],
        # Choir / vocal pad — ethereal hall.
        "choir_ethereal": lambda: [
            pb.HighShelfFilter(cutoff_frequency_hz=10000.0, gain_db=1.0),
            Rev(room_size=0.9, damping=0.25, wet_level=0.5, dry_level=0.6, width=1.0),
            Lim(),
        ],
        # Strings — cinematic hall.
        "strings_hall": lambda: [
            pb.LowShelfFilter(cutoff_frequency_hz=220.0, gain_db=1.0),
            Rev(room_size=0.8, damping=0.3, wet_level=0.42, dry_level=0.72, width=1.0),
            Lim(),
        ],
        # Bells / mallets / celesta — bright with air and a hint of delay.
        "bell_air": lambda: [
            pb.HighShelfFilter(cutoff_frequency_hz=8000.0, gain_db=2.0),
            pb.Delay(delay_seconds=0.25, feedback=0.18, mix=0.12),
            Rev(room_size=0.6, damping=0.2, wet_level=0.3, dry_level=0.85, width=1.0),
            Lim(),
        ],
        # Plucks — tight but lively.
        "pluck_bright": lambda: [
            pb.Delay(delay_seconds=0.18, feedback=0.12, mix=0.08),
            Rev(room_size=0.45, damping=0.35, wet_level=0.22, dry_level=0.88, width=1.0),
            Lim(),
        ],
        # Clean guitars — room + a whisper of chorus.
        "guitar_clean": lambda: [
            pb.Chorus(rate_hz=0.7, depth=0.15, centre_delay_ms=9.0, feedback=0.0, mix=0.12),
            Rev(room_size=0.4, damping=0.4, wet_level=0.2, dry_level=0.9, width=1.0),
            Lim(),
        ],
        # Ambient / dream — huge wash with delay + chorus.
        "dream": lambda: [
            pb.Chorus(rate_hz=0.35, depth=0.35, centre_delay_ms=14.0, feedback=0.0, mix=0.35),
            pb.Delay(delay_seconds=0.38, feedback=0.32, mix=0.25),
            Rev(room_size=0.92, damping=0.3, wet_level=0.5, dry_level=0.6, width=1.0),
            Lim(),
        ],
        # Synth leads — present, with a slap of delay.
        "lead_bright": lambda: [
            pb.HighShelfFilter(cutoff_frequency_hz=9000.0, gain_db=1.0),
            pb.Delay(delay_seconds=0.22, feedback=0.2, mix=0.12),
            Rev(room_size=0.5, damping=0.35, wet_level=0.25, dry_level=0.85, width=1.0),
            Lim(),
        ],
        # Electric / fretless / analog bass — warm, mostly dry, glued.
        "bass_warm": lambda: [
            pb.LowShelfFilter(cutoff_frequency_hz=120.0, gain_db=2.0),
            pb.Compressor(threshold_db=-18.0, ratio=2.5, attack_ms=10.0, release_ms=150.0),
            Rev(room_size=0.2, damping=0.6, wet_level=0.06, dry_level=0.97, width=1.0),
            Lim(),
        ],
        # 808 / sub — tight, sub warmth + glue, essentially dry.
        "808_clean": lambda: [
            pb.LowShelfFilter(cutoff_frequency_hz=80.0, gain_db=2.5),
            pb.Compressor(threshold_db=-16.0, ratio=3.0, attack_ms=8.0, release_ms=120.0),
            Rev(room_size=0.15, damping=0.7, wet_level=0.03, dry_level=0.99, width=1.0),
            Lim(),
        ],
        # Drums — light glue room so hits sit together; stays punchy.
        "drums_room": lambda: [
            Rev(room_size=0.25, damping=0.5, wet_level=0.08, dry_level=0.95, width=1.0),
            Lim(),
        ],
    }


# ---------------------------------------------------------------------------
# fx modifiers (the "processed" staples — no new samples needed).
# Applied around the profile chain. Sample-domain ones (reverse) run on the
# array; signal ones (sat/filter/lofi/tape/detune) are pedalboard plugins.
# ---------------------------------------------------------------------------
def _fx_plugins(name):
    pb = _pb
    if name == "sat":          # gentle harmonic grit (distorted flavor)
        return [pb.Distortion(drive_db=16.0)]
    if name == "filter":       # static low-pass "filtered synth"
        return [pb.LadderFilter(mode=pb.LadderFilter.LPF12, cutoff_hz=1400.0, drive=1.2)]
    if name == "lofi":         # bitcrush + band-limit + flutter
        return [
            pb.Bitcrush(bit_depth=11.0),
            pb.HighpassFilter(cutoff_frequency_hz=120.0),
            pb.LowpassFilter(cutoff_frequency_hz=5500.0),
            pb.Chorus(rate_hz=0.25, depth=0.06, centre_delay_ms=7.0, feedback=0.0, mix=0.15),
        ]
    if name == "tape":         # tape warmth + flutter + rolled-off top
        return [
            pb.Distortion(drive_db=6.0),
            pb.HighShelfFilter(cutoff_frequency_hz=7000.0, gain_db=-2.5),
            pb.LowShelfFilter(cutoff_frequency_hz=180.0, gain_db=1.5),
            pb.Chorus(rate_hz=0.5, depth=0.08, centre_delay_ms=6.0, feedback=0.0, mix=0.12),
        ]
    return []


def _reverse(y: np.ndarray) -> np.ndarray:
    """Reverse the rendered clip (the iconic 'reverse' swell)."""
    return np.ascontiguousarray(y[::-1])


def _detune_mix(y: np.ndarray, sr: int, cents: float = 14.0) -> np.ndarray:
    """Sum the signal with ± slightly-detuned copies (Reese/super-saw thickness)."""
    if not _HAVE_PB:
        return y
    semis = cents / 100.0
    up = _pb.Pedalboard([_pb.PitchShift(semitones=semis)])(y, sr)
    dn = _pb.Pedalboard([_pb.PitchShift(semitones=-semis)])(y, sr)
    mixed = y * 0.6 + up * 0.45 + dn * 0.45
    return mixed.astype(np.float32)


def _run_board(y: np.ndarray, sr: int, plugins) -> np.ndarray:
    if not plugins:
        return y
    board = _pb.Pedalboard(plugins)
    return board(y, sr)


def _end_fade(y: np.ndarray, sr: int, ms: float = 25.0) -> np.ndarray:
    """Short raised-cosine tail fade so the C++ hard-truncation can't click."""
    n = y.shape[0]
    f = min(int(sr * ms / 1000.0), n)
    if f <= 1:
        return y
    ramp = (0.5 * (1.0 + np.cos(np.linspace(0.0, np.pi, f)))).astype(np.float32)
    if y.ndim == 2:
        y[-f:] *= ramp[:, None]
    else:
        y[-f:] *= ramp
    return y


# ---------------------------------------------------------------------------
# Dependency-free fallback (only used if pedalboard import fails).
# ---------------------------------------------------------------------------
def _fallback_reverb(y: np.ndarray, sr: int, wet: float) -> np.ndarray:
    """Tiny Schroeder reverb (4 combs + 2 allpass) for the no-pedalboard path."""
    mono = y.mean(axis=1) if y.ndim == 2 else y
    out = np.zeros_like(mono)
    for delay_ms, g in [(29.7, 0.78), (37.1, 0.74), (41.1, 0.70), (43.7, 0.66)]:
        d = max(1, int(sr * delay_ms / 1000.0))
        buf = np.zeros(len(mono) + d, dtype=np.float32)
        buf[:len(mono)] = mono
        for i in range(d, len(buf)):
            buf[i] += g * buf[i - d]
        out += buf[:len(mono)] * 0.25
    wetv = np.tanh(out * 0.9)
    mixed = (1.0 - wet) * mono + wet * wetv
    mixed = np.tanh(mixed * 0.95) / 0.95
    return mixed.astype(np.float32)


def _fallback(y: np.ndarray, sr: int, profile: str) -> np.ndarray:
    wet_map = {
        "pad_lush": 0.4, "dream": 0.45, "choir_ethereal": 0.45, "strings_hall": 0.4,
        "ep_warm": 0.2, "bell_air": 0.28, "pluck_bright": 0.2, "guitar_clean": 0.2,
        "keys_grand": 0.14, "keys_felt": 0.2, "lead_bright": 0.25,
        "bass_warm": 0.06, "808_clean": 0.03, "drums_room": 0.08,
    }
    return _fallback_reverb(y, sr, wet_map.get(profile, 0.18))


# ---------------------------------------------------------------------------
# Public entry point.
# ---------------------------------------------------------------------------
def apply_instrument_fx(input_path: str, output_path: str,
                        profile: str = "", fx=()) -> str:
    """Bake the per-instrument wet/space treatment into ``input_path``.

    profile: a key in the profile table (e.g. ``pad_lush``); empty == no chain.
    fx:      iterable of modifier names (``reverse``/``sat``/``filter``/``lofi``/
             ``tape``/``detune``) layered on top.
    Writes to ``output_path`` (may equal ``input_path``). Never raises — on any
    error it falls back to copying the dry render through unchanged.
    """
    fx = tuple(fx or ())
    if _dry_disabled() or (not profile and not fx):
        if os.path.abspath(input_path) != os.path.abspath(output_path):
            shutil.copy2(input_path, output_path)
        return output_path

    try:
        y, sr = sf.read(input_path, always_2d=False)
        y = np.asarray(y, dtype=np.float32)

        # Sample-domain pre-step.
        if "reverse" in fx:
            y = _reverse(y)

        if _HAVE_PB:
            # pedalboard wants (channels, samples) for multichannel; 1-D for mono.
            swap = y.ndim == 2
            if swap:
                y = y.T
            if "detune" in fx:
                y = _detune_mix(y, sr)
            chain = _profile_chains().get(profile, lambda: [])()
            for name in fx:
                chain += _fx_plugins(name)
            y = _run_board(y, sr, chain)
            if swap:
                y = y.T
        else:
            y = _fallback(y, sr, profile)

        # Guard against post-FX clipping, then tail-fade.
        peak = float(np.max(np.abs(y))) if y.size else 0.0
        if peak > 0.999:
            y = y * (0.999 / peak)
        y = _end_fade(y, sr)

        sf.write(output_path, y, sr)
        return output_path
    except Exception:
        # Wet stage must never break a conversion — pass the dry render through.
        if os.path.abspath(input_path) != os.path.abspath(output_path):
            shutil.copy2(input_path, output_path)
        return output_path
