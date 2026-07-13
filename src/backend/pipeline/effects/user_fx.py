"""
User-facing per-clip effects chain (reverb, delay, distortion, …).

This is the "import the effects from somewhere" stage: instead of homegrown C++
DSP, the per-clip effects the user dials in are rendered with Spotify's
``pedalboard`` (already in the venv, already used by :mod:`instrument_fx`), with
an optional hosted high-quality reverb plugin (Dragonfly, fetched by
``setup_effects.sh``) standing in for the built-in reverb when present.

The C++ side (``EffectRenderProcessor``) sends a MONO dry clip + a JSON list of
the active effects and their parameters; we build a pedalboard chain in that
order and render a **STEREO** wet result (mono is widened so reverb/chorus/delay
actually open up). Mirrors the conventions in :mod:`instrument_fx`
(pedalboard wants ``(channels, samples)``; soundfile I/O; peak guard; tail fade).

Public API: ``apply_user_fx(input_path, output_path, effects)`` where ``effects``
is a list of dicts like ``{"type": "reverb", "wet": 0.4, "size": 0.7, ...}``.
Never raises — on any failure it passes the dry signal through (widened to
stereo) so a bad effect can never break playback.
"""

import numpy as np
import soundfile as sf

try:
    import pedalboard as _pb
    _HAVE_PB = True
except Exception:  # pragma: no cover - pedalboard ships in the venv
    _HAVE_PB = False

from .user_fx_builders import (
    _BLEND,
    _NATIVE,
    _RMS_MATCH,
    _apply_native,
    _build_one,
    _clamp,
    _distort_oversampled,
)


def _rms(y):
    return float(np.sqrt(np.mean(y ** 2))) if y.size else 0.0


def _apply_effects(stereo, sr, effects):
    """Apply effects in order, each as its own board, so saturation effects can
    be loudness-matched to their input (the change is character, not volume).
    Native LFO effects (tremolo/auto-pan) are applied directly in numpy."""
    for e in effects or []:
        try:
            t = str(e.get("type", "")).lower()
            if t in _NATIVE:
                stereo = _apply_native(t, e, stereo, sr)
                continue
            if t == "distortion":
                # Oversampled (anti-aliased) saturation, loudness-matched to the
                # input so you hear the GRIT not extra volume, then dry/wet mixed.
                pre = stereo
                wet = _distort_oversampled(stereo, sr, e)
                r_in, r_out = _rms(pre), _rms(wet)
                if r_out > 1e-6:
                    wet = wet * np.float32(min(r_in / r_out, 4.0))
                mix = _clamp(e.get("mix", 1.0), 0.0, 1.0)
                m = min(pre.shape[1], wet.shape[1])
                stereo = pre[:, :m] * np.float32(1.0 - mix) + wet[:, :m] * np.float32(mix)
                continue
            plugins = _build_one(e)
            if not plugins:
                continue
            pre = stereo
            wet = _pb.Pedalboard(plugins)(stereo, sr)
            if t in _RMS_MATCH:
                r_in, r_out = _rms(pre), _rms(wet)
                if r_out > 1e-6:
                    wet = wet * np.float32(min(r_in / r_out * 1.2, 4.0))
            if t in _BLEND:
                mix = _clamp(e.get("mix", 1.0), 0.0, 1.0)
                # pre and wet can differ in length if a plugin adds latency/tail;
                # blend over the common span.
                m = min(pre.shape[1], wet.shape[1])
                blended = pre[:, :m] * np.float32(1.0 - mix) + wet[:, :m] * np.float32(mix)
                wet = blended
            stereo = wet
        except Exception:
            continue
    return stereo


def _to_stereo(y):
    """Return audio as (2, N) float32 for stereo pedalboard processing."""
    y = np.asarray(y, dtype=np.float32)
    if y.ndim == 1:
        return np.stack([y, y], axis=0)
    if y.ndim == 2:
        # soundfile gives (N, channels); make it (channels, N)
        if y.shape[0] >= y.shape[1]:
            y = y.T
        if y.shape[0] == 1:
            return np.vstack([y, y])
        return y[:2]
    return np.zeros((2, 0), dtype=np.float32)


def _end_fade(y, sr, ms=25.0):
    """Short raised-cosine tail fade so a hard truncation can't click."""
    n = y.shape[1]
    f = min(int(sr * ms / 1000.0), n)
    if f <= 1:
        return y
    ramp = (0.5 * (1.0 + np.cos(np.linspace(0.0, np.pi, f)))).astype(np.float32)
    y[:, -f:] *= ramp
    return y


def apply_user_fx(input_path, output_path, effects):
    """Render ``input_path`` (mono dry) through the effect chain to a STEREO
    ``output_path``. ``effects`` is a list of {type, params} dicts. Never raises:
    on any failure the dry signal is passed through, widened to stereo."""
    y, sr = sf.read(input_path, always_2d=False)
    stereo = _to_stereo(y)  # (2, N)

    if _HAVE_PB and effects:
        try:
            stereo = _apply_effects(stereo, sr, effects)
        except Exception:
            stereo = _to_stereo(y)

    stereo = np.ascontiguousarray(stereo, dtype=np.float32)
    peak = float(np.max(np.abs(stereo))) if stereo.size else 0.0
    if peak > 0.999:
        stereo = stereo * (0.999 / peak)
    stereo = _end_fade(stereo, sr)

    # soundfile expects (N, channels)
    sf.write(output_path, stereo.T, sr)
    return output_path
