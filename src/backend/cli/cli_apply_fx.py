#!/usr/bin/env python3
"""
CLI wrapper for rendering a clip's user-facing effects chain.
Called by Sonora's C++ EffectRenderProcessor via subprocess.

Takes a MONO dry clip + a JSON list of active effects (in chain order) and
writes a STEREO wet WAV.

Usage:
    python3 cli_apply_fx.py --input dry.wav --output wet.wav \
        --effects '[{"type":"reverb","wet":0.4,"size":0.7,"damp":0.5}]'

    # effects can also be a path to a .json file (for long chains):
    python3 cli_apply_fx.py --input dry.wav --output wet.wav --effects-file fx.json
"""

import argparse
import json
import os
import shutil
import sys

# Ensure the pipeline package is importable (it lives one level up, at the
# backend root — this script is src/backend/cli/…)
sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))

from pipeline.effects.user_fx import apply_user_fx


def _parse_effects(args):
    if args.effects_file:
        with open(args.effects_file, "r") as f:
            return json.load(f)
    if args.effects:
        return json.loads(args.effects)
    return []


def main():
    parser = argparse.ArgumentParser(description="Render a clip's effects chain")
    parser.add_argument("--input", required=True, help="Input (mono dry) WAV path")
    parser.add_argument("--output", required=True, help="Output (stereo wet) WAV path")
    parser.add_argument("--effects", default="", help="JSON array of effects")
    parser.add_argument("--effects-file", default="", help="Path to a JSON file of effects")
    args = parser.parse_args()

    if not os.path.exists(args.input):
        print(json.dumps({"status": "error", "message": f"Input not found: {args.input}"}))
        sys.exit(1)

    try:
        effects = _parse_effects(args)
    except Exception as e:
        print(json.dumps({"status": "error", "message": f"Bad effects JSON: {e}"}))
        sys.exit(1)

    try:
        apply_user_fx(args.input, args.output, effects)
        print(json.dumps({"status": "ok", "num_effects": len(effects)}))
    except Exception as e:
        # Effects must never break playback: pass the dry signal through so the
        # C++ side still gets a usable file, but report the failure.
        try:
            if os.path.abspath(args.input) != os.path.abspath(args.output):
                shutil.copy2(args.input, args.output)
        except Exception:
            pass
        print(json.dumps({"status": "error", "message": f"FX render failed: {e}"}))
        sys.exit(1)


if __name__ == "__main__":
    main()
