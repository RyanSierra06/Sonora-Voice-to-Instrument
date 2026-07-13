#!/usr/bin/env python3
"""
CLI loudness normalizer for Sonora's destructive clip "Normalize".
Called by the C++ EffectRenderProcessor via subprocess.

Reads a MONO clip WAV, measures its integrated loudness (ITU-R BS.1770 /
LUFS via pyloudnorm), applies the gain needed to reach the target loudness,
and runs the result through a true-peak LIMITER so the clip actually reaches
the target even when it's quiet-in-loudness but already peaking (pure gain
alone can't raise such clips without clipping). Writes the processed MONO WAV
to --output (float32, lossless); C++ bakes it into the clip (undoable).

Usage:
    python3 cli_normalize.py --input clip.wav --output norm.wav \
        --target-lufs -14 --peak-db -1

Always prints a single JSON line and exits 0 with a usable result so it can
never break the app:
    {"status":"ok","gain_db":2.1,"in_lufs":-16.1,"out_lufs":-14.0,
     "limited":true,"changed":true,"peak_out":0.89,"mode":"loudness"}
"""

import argparse
import json
import math
import os
import sys

# Backend root on sys.path for consistency with the other cli/ scripts (this
# tool has no pipeline imports today).
sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))


def _db_to_lin(db):
    return float(10.0 ** (db / 20.0))


# --- Dynamic-range "even out" compression (applied BEFORE the loudness match) ---
# Tunable evening strength. The threshold is adaptive (relative to each clip's own
# RMS) so it pulls down whatever is above the clip's average regardless of absolute
# level — per the project's "no one-size-fits-all thresholds" rule. The downstream
# loudness-match restores level, so no makeup gain is needed here.
COMP_RATIO = 4.0              # higher = flatter (more evened out)
COMP_THRESH_OFFSET_DB = -2.0  # threshold = rms_db + this; lower = compress more of the body
COMP_ATTACK_MS = 3.0          # fast enough to flatten loud onsets (not just their bodies)
COMP_RELEASE_MS = 120.0


def compress_adaptive(y, sr):
    """Reduce the clip's internal dynamics (loud and quiet parts closer together)
    so Normalize visibly 'evens out' the waveform instead of just scaling it.
    Adaptive threshold relative to the clip's RMS. Returns the compressed mono
    signal (same length); on ANY failure returns the input unchanged so the
    normalizer can never break."""
    try:
        import numpy as np
        import pedalboard as pb

        sig = np.asarray(y, dtype=np.float32).reshape(-1)
        if sig.size == 0:
            return sig
        rms = float(np.sqrt(np.mean(sig.astype(np.float64) ** 2)))
        if rms <= 1e-6:
            return sig  # silence / near-silence: nothing to even out
        rms_db = 20.0 * math.log10(rms)
        threshold_db = rms_db + COMP_THRESH_OFFSET_DB

        board = pb.Pedalboard([pb.Compressor(
            threshold_db=threshold_db, ratio=COMP_RATIO,
            attack_ms=COMP_ATTACK_MS, release_ms=COMP_RELEASE_MS)])
        # pedalboard wants (channels, N); process as mono then take channel 0.
        out = np.asarray(board(sig.reshape(1, -1), sr), dtype=np.float32).reshape(-1)

        # Keep the exact input length (a plugin can return +/- a few samples).
        if out.size >= sig.size:
            out = out[:sig.size]
        else:
            out = np.pad(out, (0, sig.size - out.size))
        return out.astype(np.float32)
    except Exception:
        return y  # compression unavailable / failed -> plain loudness normalize


def main():
    parser = argparse.ArgumentParser(description="Loudness-normalize a clip to a target LUFS")
    parser.add_argument("--input", required=True, help="Input (mono) WAV path")
    parser.add_argument("--output", required=True, help="Output (mono, float32) WAV path")
    parser.add_argument("--target-lufs", type=float, default=-14.0, help="Target integrated loudness (LUFS)")
    parser.add_argument("--peak-db", type=float, default=-1.0, help="True-peak ceiling (dBFS) the limiter enforces")
    parser.add_argument("--max-gain-db", type=float, default=24.0, help="Max boost (dB) before limiting")
    args = parser.parse_args()

    info = {"status": "ok", "gain_db": 0.0, "in_lufs": None, "out_lufs": None,
            "limited": False, "changed": False, "peak_out": 0.0, "mode": "noop"}

    def finish_passthrough(y, sr, mode, message=None):
        """Write the clip unchanged so C++ always gets a usable file."""
        try:
            import soundfile as sf
            sf.write(args.output, y, sr, subtype="FLOAT")
        except Exception:
            pass
        info["mode"] = mode
        info["changed"] = False
        info["peak_out"] = float(max(abs(float(y.min())), abs(float(y.max())))) if getattr(y, "size", 0) else 0.0
        if message:
            info["message"] = message
        print(json.dumps(info))

    try:
        import numpy as np
        import soundfile as sf
    except Exception as e:
        info["status"] = "error"; info["message"] = f"deps unavailable: {e}"
        print(json.dumps(info)); return

    if not os.path.exists(args.input):
        info["status"] = "error"; info["message"] = f"input not found: {args.input}"
        print(json.dumps(info)); return

    try:
        y, sr = sf.read(args.input, always_2d=False)
        y = np.asarray(y, dtype=np.float32)
        if y.ndim > 1:
            y = y.mean(axis=1).astype(np.float32)
    except Exception as e:
        info["status"] = "error"; info["message"] = f"read failed: {e}"
        print(json.dumps(info)); return

    peak_ceiling = _db_to_lin(args.peak_db)   # e.g. -1 dBFS -> ~0.891
    max_gain = _db_to_lin(args.max_gain_db)   # e.g. +18 dB
    peak_in = float(np.max(np.abs(y))) if y.size else 0.0

    if peak_in <= 1e-6:
        finish_passthrough(y, sr, "silent")   # leave silence alone
        return

    # Even out the dynamics FIRST (denser/flatter waveform), then loudness-match the
    # compressed signal below. comp_changed forces a bake even when the loudness gain
    # is ~0 dB (a clip already at target still gets compressed).
    y_comp = compress_adaptive(y, sr)
    comp_changed = bool(y.size and float(np.max(np.abs(y_comp - y))) > 1e-4)
    peak_work = float(np.max(np.abs(y_comp))) if y_comp.size else 0.0

    def measure(sig):
        import pyloudnorm as pyln
        return float(pyln.Meter(sr).integrated_loudness(sig))

    def limit(sig):
        """Gain has been applied; round any peaks above the ceiling back under
        it WITHOUT inflating loudness. Soft-knee waveshaper: samples below
        knee*ceiling pass through untouched (pristine body), peaks above are
        smoothly compressed toward (but never reaching) the ceiling via tanh.
        Returns (audio, limited_bool). Instantaneous -> no pumping/overshoot."""
        if float(np.max(np.abs(sig))) <= peak_ceiling + 1e-4:
            return sig, False
        knee = 0.8 * peak_ceiling
        rng = peak_ceiling - knee
        a = np.abs(sig)
        out = sig.copy()
        over = a > knee
        compressed = knee + rng * np.tanh((a[over] - knee) / rng)
        out[over] = np.sign(sig[over]).astype(np.float32) * compressed.astype(np.float32)
        # Safety clamp for any float edge case.
        np.clip(out, -peak_ceiling, peak_ceiling, out=out)
        return out.astype(np.float32), True

    # Short clips can't be LUFS-measured (needs >= ~0.4 s) -> peak-normalize.
    try:
        if y_comp.size < int(0.4 * sr):
            raise ValueError("too short for LUFS")
        in_lufs = measure(y_comp)
        if not math.isfinite(in_lufs):
            raise ValueError("non-finite loudness")

        gain_db = max(min(args.target_lufs - in_lufs, args.max_gain_db), -60.0)
        gained = (y_comp * np.float32(_db_to_lin(gain_db))).astype(np.float32)
        out, limited = limit(gained)

        out_lufs = measure(out) if out.size >= int(0.4 * sr) else None
        peak_out = float(np.max(np.abs(out)))
        changed = (abs(gain_db) > 0.3) or limited or comp_changed

        sf.write(args.output, out, sr, subtype="FLOAT")
        info.update({"gain_db": gain_db, "in_lufs": in_lufs,
                     "out_lufs": (out_lufs if (out_lufs is not None and math.isfinite(out_lufs)) else None),
                     "limited": limited, "changed": bool(changed), "compressed": comp_changed,
                     "peak_out": peak_out, "mode": "loudness"})
        print(json.dumps(info))
    except Exception:
        # Peak-normalize fallback: bring the loudest sample to the ceiling.
        g = peak_ceiling / peak_work if peak_work > 1e-6 else 1.0
        g = min(g, max_gain)
        out = (y_comp * np.float32(g)).astype(np.float32)
        gain_db = 20.0 * math.log10(g) if g > 0 else 0.0
        sf.write(args.output, out, sr, subtype="FLOAT")
        info.update({"gain_db": gain_db, "in_lufs": None, "out_lufs": None,
                     "limited": False, "changed": bool(abs(gain_db) > 0.3 or comp_changed),
                     "compressed": comp_changed,
                     "peak_out": float(np.max(np.abs(out))), "mode": "peak"})
        print(json.dumps(info))


if __name__ == "__main__":
    main()
