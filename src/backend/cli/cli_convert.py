#!/usr/bin/env python3
"""
CLI wrapper for voice-to-instrument conversion.
Called by Sonora's C++ backend via subprocess.

Usage:
    python3 cli_convert.py --input input.wav --output output.wav --instrument "Violin"
    python3 cli_convert.py --input input.wav --output output.wav --instrument "drum:kick"
    python3 cli_convert.py --input input.wav --output output.wav --instrument "chord:Piano" --sensitivity 0.8

Per-note editor modes:
    # Detect notes only (no synthesis), write them to a sidecar JSON:
    python3 cli_convert.py --input input.wav --detect-only --notes-out notes.json
    # Render from an explicit note list (skip detection, pitches authoritative):
    python3 cli_convert.py --input input.wav --output out.wav --instrument "Violin" \
        --notes-in notes.json
"""

import argparse
import json
import os
import shutil
import sys

# Ensure the pipeline package is importable (it lives one level up, at the
# backend root — this script is src/backend/cli/…)
sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))

from pipeline.pipeline import (
    cleanup_job_files,
    convert_voice_to_instrument,
    detect_only,
    render_from_notes,
)


def _write_notes(path, notes):
    """Write a note list to a JSON sidecar (no-op when path is falsy)."""
    if path:
        with open(path, "w") as f:
            json.dump(notes, f)


def build_parser():
    parser = argparse.ArgumentParser(description="Convert voice audio to instrument")
    parser.add_argument("--input", required=True, help="Input WAV file path")
    parser.add_argument("--output", help="Output WAV file path (not needed for --detect-only)")
    parser.add_argument("--instrument", help="Target instrument name")
    parser.add_argument("--sensitivity", type=float, default=0.7,
                        help="Detection sensitivity (0.1-1.0, default 0.7)")
    parser.add_argument("--velocity-scale", type=float, default=1.0,
                        help="Volume scaling factor (0.1-3.0, default 1.0)")
    parser.add_argument("--key", type=int, default=-1,
                        help="Auto-tune root pitch class 0-11 (0=C..11=B), -1 = off")
    parser.add_argument("--scale", type=str, default="major",
                        help="Scale for auto-tune: 'major' or 'minor' (default major)")
    # Per-note editor plumbing
    parser.add_argument("--notes-out", help="Write detected/used notes JSON to this path")
    parser.add_argument("--notes-in", help="Render from this notes JSON (skips detection)")
    parser.add_argument("--detect-only", action="store_true",
                        help="Detect notes only; write --notes-out and exit (no synthesis)")
    return parser


def execute(args):
    """Run one request with pre-parsed args; returns the success-result dict.

    Raises ValueError for user-facing errors (printed as their bare message,
    matching main()'s historical output) and lets everything else propagate
    (printed with the "Conversion failed: " prefix). Shared by the one-shot
    main() below and the persistent cli_worker.py, so both paths run the
    EXACT same code per request.
    """
    if not os.path.exists(args.input):
        raise ValueError(f"Input file not found: {args.input}")

    # --- Mode 1: detect-only (populate the editor, no audio rendered) ---
    if args.detect_only:
        notes = detect_only(
            args.input,
            sensitivity=args.sensitivity,
            instrument=(args.instrument or ""),
            key_root=args.key,
            scale=args.scale,
        )
        _write_notes(args.notes_out, notes)
        return {"status": "ok", "num_notes": len(notes)}

    if not args.output:
        raise ValueError("--output is required")

    instrument = args.instrument or "Acoustic Grand Piano"

    # --- Mode 2: render from an explicit note list (per-note edit) ---
    if args.notes_in:
        with open(args.notes_in) as f:
            notes_in = json.load(f)
        result = render_from_notes(
            audio_path=args.input,
            notes_in=notes_in,
            instrument=instrument,
            velocity_scale=args.velocity_scale,
        )
    else:
        # --- Mode 3: normal conversion (detect + synthesize) ---
        result = convert_voice_to_instrument(
            audio_path=args.input,
            sensitivity=args.sensitivity,
            velocity_scale=args.velocity_scale,
            instrument=instrument,
            key_root=args.key,
            scale=args.scale,
        )

    # Copy the instrument WAV to the requested output path, then delete the
    # job's scratch files — nothing reads them after this point (the app only
    # ever consumes the copy and the --notes-out sidecar), and a failed copy
    # ends the job anyway, so the finally covers both outcomes.
    try:
        shutil.copy2(result["instrument_path"], args.output)

        # Export the note list the editor needs (detected, or the ones rendered)
        _write_notes(args.notes_out, result.get("notes", []))
    finally:
        cleanup_job_files(
            result.get("original_path"),
            result.get("midi_path"),
            result.get("instrument_path"),
        )

    return {
        "status": "ok",
        "num_notes": result["num_notes"],
        "duration": result["duration"],
        "instrument": result["instrument"],
    }


def main():
    args = build_parser().parse_args()

    try:
        print(json.dumps(execute(args)))
    except ValueError as e:
        print(json.dumps({"status": "error", "message": str(e)}))
        sys.exit(1)
    except Exception as e:
        print(json.dumps({"status": "error", "message": f"Conversion failed: {str(e)}"}))
        sys.exit(1)


if __name__ == "__main__":
    main()
