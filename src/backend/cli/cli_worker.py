#!/usr/bin/env python3
"""Persistent warm worker for cli_convert requests.

Spawned once by the app (VoiceToInstrumentProcessor) and kept alive so the
heavy interpreter + librosa/numpy/scipy imports (and, lazily, the tri-tracker
torch models) are paid ONCE per session instead of per conversion. Each request
runs the exact same cli_convert.execute() the one-shot CLI runs, on the same
temp-file handoff, so outputs are byte-identical by construction — only the
process spawn/import overhead disappears.

Protocol (line-based over stdin/stdout):
  parent -> worker : {"id": N, "argv": ["--input", ..., "--notes-out", ...]}
                     {"id": N, "op": "ping"}
  worker -> parent : @@READY@@                       (once, after imports)
                     @@RESULT@@ {"id": N, "status": "ok"|"error", ...}

The result payload mirrors what cli_convert.main() prints, so the app parses
both paths with the same code. sys.stdout is pointed at stderr for the whole
process so a stray library print can never corrupt the protocol stream; the
app collects stderr in a log file. Exceptions become error responses — the
worker itself never crashes on a bad request.
"""

import json
import os
import sys

# Ensure the pipeline package is importable (backend root, one level up) without
# relying on cli_convert's own bootstrap having run first.
sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))


def main():
    real_stdout = sys.stdout
    sys.stdout = sys.stderr  # stray prints (ours or any library's) go to the log

    # The one-time warm cost: importing cli_convert pulls in the whole pipeline.
    import cli_convert
    from pipeline.audio import audio_load_cache

    parser = cli_convert.build_parser()
    print("@@READY@@", file=real_stdout, flush=True)

    for line in sys.stdin:
        line = line.strip()
        if not line:
            continue
        rid = None
        try:
            req = json.loads(line)
            rid = req.get("id")
            if req.get("op") == "ping":
                resp = {"id": rid, "status": "ok"}
            else:
                args = parser.parse_args(req["argv"])
                audio_load_cache.clear()  # per-request cache, same as one-shot exit
                resp = {"id": rid, **cli_convert.execute(args)}
        except ValueError as e:
            resp = {"id": rid, "status": "error", "message": str(e)}
        except SystemExit:  # argparse rejected the argv
            resp = {"id": rid, "status": "error", "message": "Bad arguments"}
        except Exception as e:  # noqa: BLE001 — same shaping as cli_convert.main()
            resp = {"id": rid, "status": "error", "message": f"Conversion failed: {str(e)}"}
        print("@@RESULT@@ " + json.dumps(resp), file=real_stdout, flush=True)


if __name__ == "__main__":
    main()
