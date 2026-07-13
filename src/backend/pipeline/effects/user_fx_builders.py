"""Per-effect pedalboard/numpy builders for the user FX chain — plugin hosting and parameter
mapping (_build_one), the native tremolo/autopan implementations, and the oversampled distortion
shaper. The chain module user_fx.py keeps the public apply_user_fx."""

import glob
import os

import numpy as np

try:
    import pedalboard as _pb
    _HAVE_PB = True
except Exception:  # pragma: no cover - pedalboard ships in the venv
    _HAVE_PB = False

try:
    from scipy import signal as _sig
    _HAVE_SCIPY = True
except Exception:
    _HAVE_SCIPY = False

# repo root = two levels above src/backend (this file is src/backend/pipeline/effects/…).
_REPO_ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.dirname(
    os.path.dirname(os.path.abspath(__file__))))))
PLUGINS_DIR = os.path.join(_REPO_ROOT, "resources", "plugins")


def _clamp(v, lo, hi):
    try:
        v = float(v)
    except (TypeError, ValueError):
        return lo
    return lo if v < lo else hi if v > hi else v


# ---------------------------------------------------------------------------
# Hosted reverb plugin (Dragonfly etc.) — optional quality upgrade over the
# built-in Schroeder reverb. Loaded once; param names are matched fuzzily and
# wrapped in try/except so a version mismatch can never break the render.
# ---------------------------------------------------------------------------
_reverb_plugin = "unset"


def _hosted_reverb():
    global _reverb_plugin
    if _reverb_plugin != "unset":
        return _reverb_plugin
    _reverb_plugin = None
    if not _HAVE_PB:
        return None
    patterns = ["Dragonfly*Hall*.vst3", "Dragonfly*Room*.vst3",
                "Dragonfly*Reverb*.vst3", "Dragonfly*.vst3"]
    for pat in patterns:
        for path in sorted(glob.glob(os.path.join(PLUGINS_DIR, pat))):
            try:
                _reverb_plugin = _pb.load_plugin(path)
                return _reverb_plugin
            except Exception:
                continue
    return None


def _set_frac(plugin, name, frac):
    """Set parameter ``name`` to ``frac`` (0..1) of its numeric range. Returns
    True if the parameter exists and was set."""
    try:
        if name not in plugin.parameters:
            return False
        rng = plugin.parameters[name].range
        lo = float(rng[0]) if rng and rng[0] is not None else 0.0
        hi = float(rng[1]) if rng and rng[1] is not None else 1.0
        setattr(plugin, name, lo + _clamp(frac, 0.0, 1.0) * (hi - lo))
        return True
    except Exception:
        return False


def _set_plugin_params(plugin, wet, size, damp,
                       predelay=0.0, diffusion=0.5, modulation=0.3, lowdamp=0.0):
    """Map our reverb detail params (all 0..1) onto a hosted reverb plugin.

    Dragonfly (Hall/Room/Plate/EarlyReflections) gets an explicit, correct
    mapping (it has no single 'wet' — it uses dry/early/late levels). Any other
    reverb plugin falls back to a guarded fuzzy match. Info/setup params
    (buffer/sample-rate) are never touched."""
    try:
        names = set(plugin.parameters.keys())
    except Exception:
        return

    # --- Dragonfly family ---------------------------------------------------
    if "dry_level" in names and ("late_level" in names or "early_level" in names):
        _set_frac(plugin, "dry_level",   1.0 - 0.6 * wet)   # keep some dry present
        _set_frac(plugin, "early_level", 0.4 * wet)
        _set_frac(plugin, "late_level",  wet)
        _set_frac(plugin, "size_m",      0.2 + 0.7 * size)
        _set_frac(plugin, "decay_s",     0.15 + 0.7 * size)
        _set_frac(plugin, "predelay_ms", predelay)           # detail: Pre-Delay
        _set_frac(plugin, "diffuse",     0.3 + 0.6 * diffusion)  # detail: Diffusion
        _set_frac(plugin, "modulation",  modulation)         # detail: Modulation
        _set_frac(plugin, "spin_hz",     modulation)
        _set_frac(plugin, "high_cut_hz", 1.0 - 0.6 * damp)   # more High Damp -> darker
        _set_frac(plugin, "low_cut_hz",  lowdamp)            # detail: Low Damp -> trim lows
        _set_frac(plugin, "width",       1.0)
        return

    # --- Generic reverb fallback -------------------------------------------
    for name in names:
        low = name.lower()
        if "buffer" in low or "sample_rate" in low or "frames" in low:
            continue  # never set engine/info params
        if "dry" in low and "wet" not in low:
            _set_frac(plugin, name, 1.0 - wet)
        elif "wet" in low or "late" in low or ("mix" in low and "dry" not in low):
            _set_frac(plugin, name, wet)
        elif "early" in low:
            _set_frac(plugin, name, 0.5 * wet)
        elif "size" in low or "decay" in low:
            _set_frac(plugin, name, 0.25 + 0.7 * size)
        elif "width" in low:
            _set_frac(plugin, name, 1.0)
        elif ("damp" in low) or ("high_cut" in low) or ("high cut" in low):
            _set_frac(plugin, name, 1.0 - 0.6 * damp)


# ---------------------------------------------------------------------------
# Per-effect → pedalboard plugin(s). Each returns a list (possibly empty).
# Values arrive already "dialed in" by the app's macro/detailed sliders, so we
# mostly translate units (normalised → Hz/dB/seconds) and clamp.
# ---------------------------------------------------------------------------
def _build_one(e):
    pb = _pb
    t = str(e.get("type", "")).lower()

    if t == "reverb":
        wet = _clamp(e.get("wet", 0.0), 0.0, 1.0)
        size = _clamp(e.get("size", 0.5), 0.0, 1.0)
        damp = _clamp(e.get("damp", 0.5), 0.0, 1.0)
        predelay = _clamp(e.get("predelay", 0.0) / 100.0, 0.0, 1.0)   # ms (0-100) → 0..1
        diffusion = _clamp(e.get("diffusion", 0.5), 0.0, 1.0)
        modulation = _clamp(e.get("modulation", 0.3), 0.0, 1.0)
        lowdamp = _clamp(e.get("lowdamp", 0.0), 0.0, 1.0)
        host = _hosted_reverb()
        if host is not None:
            _set_plugin_params(host, wet, size, damp, predelay, diffusion, modulation, lowdamp)
            return [host]
        return [pb.Reverb(room_size=_clamp(0.2 + 0.75 * size, 0.0, 1.0),
                          damping=damp,
                          wet_level=wet,
                          dry_level=_clamp(1.0 - 0.6 * wet, 0.0, 1.0),
                          width=1.0)]

    if t == "delay":
        out = [pb.Delay(delay_seconds=_clamp(e.get("timeMs", 300.0) / 1000.0, 0.0, 4.0),
                        feedback=_clamp(e.get("feedback", 0.3), 0.0, 0.95),
                        mix=_clamp(e.get("mix", 0.0), 0.0, 1.0))]
        # Detail: tone control — roll off the repeats' high end.
        cutoff = _clamp(e.get("cutoff", 12000.0), 200.0, 18000.0)
        if cutoff < 17000.0:
            out.append(pb.LowpassFilter(cutoff_frequency_hz=cutoff))
        return out

    if t == "pitch":
        st = _clamp(e.get("semitones", 0.0), -24.0, 24.0)
        return [pb.PitchShift(semitones=st)]

    if t == "compressor":
        out = [pb.Compressor(threshold_db=_clamp(e.get("thresholdDb", 0.0), -60.0, 0.0),
                             ratio=_clamp(e.get("ratio", 2.0), 1.0, 20.0),
                             attack_ms=_clamp(e.get("attackMs", 10.0), 0.1, 200.0),
                             release_ms=_clamp(e.get("releaseMs", 100.0), 5.0, 2000.0))]
        mk = _clamp(e.get("makeupDb", 0.0), 0.0, 30.0)
        if mk > 0.01:
            out.append(pb.Gain(gain_db=mk))
        return out

    if t == "eq":
        out = []
        lg = _clamp(e.get("lowGain", 0.0), -24.0, 24.0)
        hg = _clamp(e.get("highGain", 0.0), -24.0, 24.0)
        og = _clamp(e.get("outputGain", 0.0), -24.0, 24.0)
        if abs(lg) > 0.01:
            out.append(pb.LowShelfFilter(cutoff_frequency_hz=_clamp(e.get("lowFreq", 100.0), 20.0, 500.0),
                                         gain_db=lg))
        if abs(hg) > 0.01:
            out.append(pb.HighShelfFilter(cutoff_frequency_hz=_clamp(e.get("highFreq", 8000.0), 2000.0, 20000.0),
                                          gain_db=hg))
        # pedalboard has no peaking filter; approximate a mid bell with a
        # PeakFilter if this build exposes one, else skip the mid band.
        mg = _clamp(e.get("midGain", 0.0), -24.0, 24.0)
        if abs(mg) > 0.01 and hasattr(pb, "PeakFilter"):
            out.append(pb.PeakFilter(cutoff_frequency_hz=_clamp(e.get("midFreq", 1000.0), 200.0, 8000.0),
                                     gain_db=mg, q=_clamp(e.get("midQ", 1.0), 0.1, 10.0)))
        if abs(og) > 0.01:
            out.append(pb.Gain(gain_db=og))
        return out

    if t == "chorus":
        # Keep it a gentle, IN-TUNE thickening. High depth / feedback / short
        # delay turn pedalboard's Chorus into vibrato (pitch warble), which is
        # what made it sound "out of tune" — so cap depth, kill feedback, and
        # keep the delay in true chorus range (12-30 ms).
        return [pb.Chorus(rate_hz=_clamp(e.get("rate", 0.8), 0.1, 4.0),
                          depth=_clamp(e.get("depth", 0.2), 0.0, 0.35),
                          centre_delay_ms=_clamp(e.get("centreDelayMs", 15.0), 12.0, 30.0),
                          feedback=_clamp(e.get("feedback", 0.0), 0.0, 0.25),
                          mix=_clamp(e.get("mix", 0.0), 0.0, 1.0))]

    if t == "flanger":
        # Short modulated delay + feedback = the metallic "jet" sweep.
        amount = _clamp(e.get("amount", 0.0), 0.0, 1.0)
        rate = _clamp(e.get("rate", 0.3), 0.05, 4.0)
        return [pb.Chorus(rate_hz=rate, depth=_clamp(0.3 + 0.4 * amount, 0.0, 0.8),
                          centre_delay_ms=2.0, feedback=_clamp(0.7 * amount, 0.0, 0.85),
                          mix=0.5)]

    if t == "distortion":
        # macro drive 0..1. pedalboard's Distortion (tanh) clips the waveform but
        # also makes it much louder (RMS +~9dB at drive 0.5), so on its own it
        # just sounds "louder". Compensate the level so you hear the GRIT, not
        # volume, and roll off the harsh fizz at high drive with a tone low-pass.
        # Drive into tanh clipping + a tone low-pass to tame fizz. Loudness is
        # matched back to the input by _apply_effects (RMS-match) so the audible
        # change is the GRIT, not the volume.
        drive = _clamp(e.get("drive", 0.0), 0.0, 1.0)
        tone = _clamp(e.get("tone", 4000.0), 200.0, 12000.0)  # detail: Tone low-pass
        dtype = int(e.get("dtype", 0))                        # detail: 0 soft, 1 hard, 2 tape
        if dtype == 1 and hasattr(pb, "Clipping"):
            shaper = pb.Clipping(threshold_db=_clamp(-3.0 - 30.0 * drive, -40.0, -1.0))
        elif dtype == 2:
            shaper = pb.Distortion(drive_db=drive * 22.0)     # tape: softer drive
        else:
            shaper = pb.Distortion(drive_db=drive * 36.0)     # soft tanh
        return [shaper, pb.LowpassFilter(cutoff_frequency_hz=tone)]

    if t == "phaser":
        amount = _clamp(e.get("amount", 0.0), 0.0, 1.0)
        rate = _clamp(e.get("rate", 0.5), 0.05, 8.0)
        return [pb.Phaser(rate_hz=rate, depth=amount,
                          feedback=0.5 * amount, mix=amount)]

    if t == "lofi":
        # Dusty/vintage character: reduce bit depth + sample rate, then band-limit.
        amount = _clamp(e.get("amount", 0.0), 0.0, 1.0)
        tone = _clamp(e.get("tone", 6000.0), 1000.0, 12000.0)
        out = [pb.Bitcrush(bit_depth=_clamp(16.0 - 11.0 * amount, 4.0, 16.0))]
        sr_target = _clamp(44100.0 - 38000.0 * amount, 4000.0, 44100.0)
        if amount > 0.02:
            out.append(pb.Resample(target_sample_rate=sr_target))
        out.append(pb.HighpassFilter(cutoff_frequency_hz=180.0))
        out.append(pb.LowpassFilter(cutoff_frequency_hz=tone))
        return out

    if t == "tape":
        # Warm analog "produced" sheen: gentle saturation (level-compensated) +
        # tilt EQ (lift lows, soften highs) + a touch of wobble.
        amount = _clamp(e.get("amount", 0.0), 0.0, 1.0)
        wobble = _clamp(e.get("wobble", 0.5), 0.0, 1.0)
        return [pb.Distortion(drive_db=12.0 * amount),
                pb.Gain(gain_db=-9.0 * amount),
                pb.LowShelfFilter(cutoff_frequency_hz=200.0, gain_db=3.0 * amount),
                pb.HighShelfFilter(cutoff_frequency_hz=7000.0, gain_db=-3.0 * amount),
                pb.Chorus(rate_hz=0.5, depth=0.1, centre_delay_ms=7.0,
                          feedback=0.0, mix=0.25 * wobble)]

    if t == "telephone":
        # Band-passed "phone/radio" voice with GSM codec crunch at higher amounts.
        amount = _clamp(e.get("amount", 0.0), 0.0, 1.0)
        drive = _clamp(e.get("drive", 0.3), 0.0, 1.0)
        out = [pb.HighpassFilter(cutoff_frequency_hz=_clamp(300.0 + 200.0 * amount, 300.0, 600.0)),
               pb.LowpassFilter(cutoff_frequency_hz=_clamp(3400.0 - 600.0 * amount, 2400.0, 3400.0)),
               pb.Distortion(drive_db=12.0 * drive)]
        if amount > 0.4 and hasattr(pb, "GSMFullRateCompressor"):
            out.append(pb.GSMFullRateCompressor())
        return out

    if t == "filter":
        ftype = int(e.get("filterType", 0))
        cutoff = _clamp(e.get("cutoff", 1000.0), 20.0, 20000.0)
        reso = _clamp(e.get("resonance", 0.0), 0.0, 1.0)
        L = pb.LadderFilter
        mode = {0: L.LPF12, 1: L.HPF12, 2: L.BPF12, 3: L.LPF24}.get(ftype, L.LPF12)
        return [L(mode=mode, cutoff_hz=cutoff, resonance=_clamp(reso, 0.0, 0.99), drive=1.0)]

    if t == "limiter":
        return [pb.Limiter(threshold_db=_clamp(e.get("thresholdDb", 0.0), -30.0, 0.0),
                           release_ms=_clamp(e.get("releaseMs", 100.0), 10.0, 1000.0))]

    if t == "gate":
        return [pb.NoiseGate(threshold_db=_clamp(e.get("thresholdDb", -40.0), -80.0, 0.0),
                             ratio=_clamp(e.get("range", 10.0), 1.0, 100.0),
                             attack_ms=_clamp(e.get("attackMs", 1.0), 0.1, 50.0),
                             release_ms=_clamp(e.get("releaseMs", 100.0), 10.0, 500.0))]

    return []


# Effects whose perceived loudness should track the input (saturation that would
# otherwise just sound "louder"). Their wet output is RMS-matched to their input.
# (distortion is handled by its own oversampled path with RMS-match built in.)
_RMS_MATCH = set()

# Effects with no built-in wet/dry that get a dry/wet blend by their "mix" param
# (after any RMS-match), so the Mix slider is meaningful. reverb/delay/chorus
# carry their own internal mix, so they are NOT in this set.
_BLEND = {"filter"}


# ---------------------------------------------------------------------------
# High-quality distortion: oversampled waveshaping. Digital distortion aliases
# badly because the nonlinearity creates harmonics above Nyquist that fold back
# as inharmonic "fizz". We upsample 4x, shape, anti-alias low-pass, then
# downsample — the standard way to make saturation sound clean/analog.
# ---------------------------------------------------------------------------
_OS = 4  # oversampling factor


def _butter_lp(x, sr, cutoff, order=8):
    cutoff = min(float(cutoff), 0.49 * sr)
    sos = _sig.butter(order, cutoff / (0.5 * sr), btype="low", output="sos")
    return _sig.sosfiltfilt(sos, x).astype(np.float32)


def _shape(x, drive, dtype):
    """Waveshaping nonlinearity. dtype: 0 soft tanh, 1 hard clip, 2 tape (softer)."""
    if dtype == 1:  # hard clip — brighter, more aggressive
        thr = 1.0 / (1.0 + 8.0 * drive)
        return (np.clip(x, -thr, thr) / max(thr, 1e-6) * 0.9).astype(np.float32)
    pre_db = (22.0 if dtype == 2 else 36.0) * drive  # tape is gentler than soft
    pre = 10.0 ** (pre_db / 20.0)
    return np.tanh(x * pre).astype(np.float32)


def _distort_oversampled(stereo, sr, e):
    """Oversampled, anti-aliased distortion on a (2, N) buffer. Falls back to a
    plain (non-oversampled) shape if scipy is unavailable."""
    drive = _clamp(e.get("drive", 0.0), 0.0, 1.0)
    if drive <= 0.001:
        return stereo
    tone = _clamp(e.get("tone", 4000.0), 200.0, 12000.0)  # detail: Tone low-pass
    dtype = int(e.get("dtype", 0))                         # detail: 0 soft, 1 hard, 2 tape
    n = stereo.shape[1]
    out = np.empty_like(stereo)
    for ch in range(stereo.shape[0]):
        x = stereo[ch]
        if _HAVE_SCIPY:
            up = _sig.resample_poly(x, _OS, 1).astype(np.float32)
            sh = _shape(up, drive, dtype)
            sh = _butter_lp(sh, sr * _OS, 0.45 * sr, order=8)  # kill images before decimation
            down = _sig.resample_poly(sh, 1, _OS).astype(np.float32)
            y = down[:n] if down.shape[0] >= n else np.pad(down, (0, n - down.shape[0]))
            y = _butter_lp(y, sr, tone, order=4)               # tone shaping
        else:
            y = _shape(x.astype(np.float32), drive, dtype)
        out[ch] = y
    return out

# Effects implemented directly in numpy (LFO amplitude/pan) rather than via a
# pedalboard plugin — handled before the plugin path in _apply_effects.
_NATIVE = {"tremolo", "autopan"}


def _apply_native(t, e, stereo, sr):
    """Native numpy modulation effects on a (2, N) stereo buffer."""
    n = stereo.shape[1]
    if n == 0:
        return stereo
    tt = (np.arange(n, dtype=np.float32) / float(sr))

    if t == "tremolo":
        amount = _clamp(e.get("amount", 0.0), 0.0, 1.0)
        rate = _clamp(e.get("rate", 5.0), 0.1, 14.0)
        lfo = (1.0 - amount * (0.5 - 0.5 * np.cos(2.0 * np.pi * rate * tt))).astype(np.float32)
        return stereo * lfo

    if t == "autopan":
        amount = _clamp(e.get("amount", 0.0), 0.0, 1.0)
        rate = _clamp(e.get("rate", 2.0), 0.05, 8.0)
        pan = amount * np.sin(2.0 * np.pi * rate * tt)        # -amount..amount
        ang = (pan + 1.0) * (np.pi / 4.0)
        lg = (np.sqrt(2.0) * np.cos(ang)).astype(np.float32)  # equal-power; centre = unity
        rg = (np.sqrt(2.0) * np.sin(ang)).astype(np.float32)
        out = stereo.copy()
        out[0] *= lg
        out[1] *= rg
        return out

    return stereo
