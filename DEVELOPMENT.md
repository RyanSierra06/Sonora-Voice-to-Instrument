# Developing Sonora locally

This guide covers everything you need to clone Sonora and work on it in your own
development environment on **macOS** or **Windows** — building the app, setting up
the Python voice→instrument backend, and (optionally) provisioning the instrument
content so conversions sound their best.

> The [`Install`](README.md#install) section of the README is for **end users** running
> the packaged installer. This document is for **developers** building from a clone. The
> packaged installer provisions the Python backend, engines, and instrument content for
> you; the developer build scripts deliberately do **not**, so those steps are manual
> here (see [Set up the Python backend](#3-set-up-the-python-backend-required-for-translation)).

---

## Architecture at a glance

Sonora is two programs that talk over a subprocess boundary:

- **`src/frontend/`** — the C++ [JUCE](https://juce.com) desktop app (the DAW GUI). This
  is what `build.ps1` / `build.sh` compile.
- **`src/backend/`** — a **Python** pipeline (`cli/` + `pipeline/`) that does the actual
  voice→instrument conversion: pitch detection and synthesis. The GUI shells out to it.

Because of this split, **building the app is not enough to make "translation" work.** When
you add an audio clip, the GUI runs `src/backend/cli/cli_convert.py` through a Python
**virtual environment** at `src/backend/.venv`. If that venv is missing, every conversion
instantly returns *"Voice-to-instrument pipeline not available"* and nothing happens. The
GUI (home screen, editor, playback) runs fine without it — only conversion needs it.

---

## Prerequisites

| | macOS | Windows |
|---|---|---|
| Compiler | Xcode Command Line Tools (`xcode-select --install`) | Visual Studio 2022 with **Desktop development with C++** |
| Build tools | CMake ≥ 3.21, `git` (via Xcode CLT / [Homebrew](https://brew.sh)) | CMake ≥ 3.21 and `git` (CMake/Ninja also come with VS's "C++ CMake tools" component) |
| Audio lib | PortAudio — auto-installed via `brew install portaudio` | PortAudio via [vcpkg](https://vcpkg.io): `vcpkg install portaudio:x64-windows` |
| Python | **3.10–3.12** (`python3 --version`) | **3.10–3.12** (`python --version`) |

> **Python must be 3.10–3.12.** The pipeline pins `numpy<2`, which has no wheels for
> Python 3.13+. Check with `python --version` (Windows) / `python3 --version` (macOS).

The build scripts auto-download JUCE 8.0.12 into `modules/juce` if it isn't already there,
and on Windows they import the MSVC environment themselves (a plain PowerShell works — no
Developer prompt needed) and auto-detect vcpkg (including `%USERPROFILE%\vcpkg`).

---

## 1. Clone

```bash
git clone https://github.com/RyanSierra06/Sonora-Voice-to-Instrument.git Sonora
cd Sonora
```

---

## 2. Build and run the GUI

**Windows** (PowerShell, from the repo root):

```powershell
.\scripts\win\run.ps1              # incremental build + launch
.\scripts\win\run.ps1 -Yes         # build + launch, skip the "run now?" prompt
.\scripts\win\run.ps1 clean        # wipe build\ and rebuild from scratch
.\scripts\win\build.ps1            # build only, no launch (prints the exe path)
```

If PowerShell blocks the script with *"running scripts is disabled on this system,"* that's
the default Windows execution policy — allow local scripts once with:

```powershell
Set-ExecutionPolicy -Scope CurrentUser -ExecutionPolicy RemoteSigned
```

(or run a single invocation with `powershell -ExecutionPolicy Bypass -File .\scripts\win\run.ps1`).

**macOS** (Terminal, from the repo root):

```bash
scripts/mac/run.sh                 # incremental build + launch
scripts/mac/run.sh clean           # full rebuild from scratch
scripts/mac/build.sh               # build only, no launch
```

Both platforms build the GUI app only. Pass `-Full` (Windows) / build the `vst_render`
target (macOS) if you need the headless VST host used by the "vst" synth engine. The built
binary lands at `build/Sonora_artefacts/Release/Sonora.exe` (Windows) or
`build/Sonora_artefacts/Release/Sonora.app` (macOS).

At this point the app launches, but **adding a clip won't translate yet** — do step 3.

---

## 3. Set up the Python backend (required for translation)

Create the virtualenv the GUI looks for and install the pipeline's dependencies. Use a
**Python 3.10–3.12** interpreter.

**Windows:**

```powershell
cd src\backend
python -m venv .venv
.\.venv\Scripts\python.exe -m pip install --upgrade pip
.\.venv\Scripts\python.exe -m pip install -r pipeline\requirements.txt
cd ..\..
```

**macOS:**

```bash
cd src/backend
python3 -m venv .venv
.venv/bin/python3 -m pip install --upgrade pip
.venv/bin/python3 -m pip install -r pipeline/requirements.txt
cd ../..
```

This creates the interpreter the app resolves — `src/backend/.venv/Scripts/python.exe`
(Windows) or `src/backend/.venv/bin/python3` (macOS) — and installs librosa, scipy,
soundfile, pretty-midi, pedalboard, etc. (a couple of minutes; no large ML libraries).

Relaunch with `run.ps1` / `run.sh` and conversions will work. To confirm the pipeline
directly, without the GUI:

```bash
# from src/backend, using the venv interpreter:
.venv/Scripts/python.exe cli/cli_convert.py --input some_voice.wav --detect-only --notes-out notes.json
# -> {"status": "ok", "num_notes": N}
```

> **Optional, higher accuracy:** the pipeline can use PyTorch pitch trackers
> (`torchcrepe`/`torchfcpe`). They're intentionally left out of `requirements.txt` to keep
> installs small; it runs fine without them (classical pYIN path).

---

## 4. Native render tools (FluidSynth is required)

The venv detects notes, but **rendering those notes to audio needs a native synth
executable** — the venv alone is not enough. The pipeline resolves each tool in this order:
a `SONORA_<TOOL>` env override → a bundled copy at `<repo-root>/bin/<tool>.exe` → the bare
name on `PATH` ([src/backend/pipeline/synthesis/synthesizer.py](src/backend/pipeline/synthesis/synthesizer.py)).

- **FluidSynth — required for any audio output.** Renders MIDI→WAV through the soundfont.
  Windows has no system FluidSynth, so a dev checkout has nothing to render with and
  conversions fail with *"[WinError 2] The system cannot find the file specified."* Fix it by
  putting `fluidsynth.exe` **and its DLLs** in `<repo-root>/bin/` (or on `PATH`, or set
  `SONORA_FLUIDSYNTH`). Download the `fluidsynth-*-win10-x64.zip` from the
  [FluidSynth releases](https://github.com/FluidSynth/fluidsynth/releases) and copy the
  contents of its `bin/` into `<repo-root>/bin/`. On macOS: `brew install fluid-synth`.
- **ffmpeg / ffprobe — optional.** Only needed to import **non-WAV** audio. Same
  `<repo-root>/bin/` or `PATH`. macOS: `brew install ffmpeg`.
- **sfizz_render — optional, higher-fidelity SFZ.** `scripts/win/setup_engine.ps1` (or
  `scripts/mac/setup_engine.sh`) builds it into `src/backend/bin/`. Without it, SFZ
  multisample instruments fall back to the FluidSynth soundfont (still audible). *On Windows
  this compiles sfizz from source — needs CMake + MSVC on `PATH`; run it from a Developer
  PowerShell or after the app build has imported the MSVC env. If a clone fails with
  "Filename too long", your repo path is too deep — the script enables git long paths, but you
  may need to move the clone somewhere shorter like `C:\Sonora`.*
- **vst_render — for the "vst"/Surge engine.** Built with the app: `build.ps1 -Full` (Windows)
  or the `vst_render` target (macOS); lands in `src/backend/bin/`.

## 5. Instrument content (soundfonts and libraries)

**`setup_soundfont` is effectively required** — it installs `FluidR3_GM.sf2`, the General
MIDI voice every instrument falls back to; without it synthesis is badly degraded. The rest
are optional quality upgrades (~1–2 GB total, all gitignored); everything degrades gracefully
to the GM fallback if absent. Windows scripts are in `scripts/win/`; the macOS equivalents are
the same names in `scripts/mac/` with a `.sh` extension.

| Script | What it provisions | Notes |
|---|---|---|
| `setup_soundfont.ps1` | `FluidR3_GM.sf2` GM soundfont (~140 MB) + `trap_kit.sf2` → `resources/soundfonts/` | **Run this first** — the fallback voice for every instrument. |
| `setup_instruments.ps1` | FreePats CC0 SFZ instruments → `resources/instruments/freepats/` | Small, public-domain. |
| `setup_instruments_hq.ps1` | Rhodes Mk I + Salamander grand SFZ multisamples | Salamander is CC-BY (attribution required). |
| `setup_instruments_sampled.ps1` | Korg X5D, Mellotron, orchestra libraries, marimba | Larger sampled content. |
| `setup_plugins.ps1` | Surge XT VST3 (the "vst" engine) → `resources/plugins/` | Needs `vst_render` built (`-Full`). |
| `setup_effects.ps1` | Dragonfly Reverb VST3 (per-clip Reverb) → `resources/plugins/` | Falls back to pedalboard reverb. |

---

## How the app finds the backend

`VoiceToInstrumentProcessor::resolveBackendDir()` ([src/frontend/voice/VoiceToInstrument.cpp](src/frontend/voice/VoiceToInstrument.cpp))
resolves the backend in this order, and a directory only counts if it contains both
`cli/cli_convert.py` **and** a built venv interpreter:

1. `$SONORA_V2I_DIR` (env var) — point this at any valid `backend` dir to override.
2. Walking up from the compiled-in source path — this finds `src/backend` in your clone.
3. The installed location — `%APPDATA%\Sonora\src\backend` (Windows) /
   `~/Library/Application Support/Sonora/src/backend` (macOS).

So a running clone with a valid `.venv` takes precedence over any installed copy. On
startup the app logs a line you can check:
`[VoiceToInstrument] backendDir=… python=… available=yes|no`.

---

## Troubleshooting

- **"Voice-to-instrument pipeline not available" / nothing happens on convert** — the venv
  is missing or incomplete. Do [step 3](#3-set-up-the-python-backend-required-for-translation).
  Confirm `src/backend/.venv/Scripts/python.exe` (Windows) / `.venv/bin/python3` (macOS) exists.
- **`pip install` fails on numpy/scipy** — you're likely on Python 3.13+. Recreate the venv
  with a 3.10–3.12 interpreter (`python --version` to check; delete `.venv` and redo step 3).
- **Conversion fails with `[WinError 2] The system cannot find the file specified`** — the
  FluidSynth binary isn't found. Install it per [step 4](#4-native-render-tools-fluidsynth-is-required)
  (`fluidsynth.exe` + DLLs in `<repo-root>/bin/`).
- **Notes are detected but audio is silent/poor** — run `setup_soundfont` (and optionally the
  instrument packs) from [step 5](#5-instrument-content-soundfonts-and-libraries).
- **Windows: `running scripts is disabled on this system`** — set the execution policy (see
  [step 2](#2-build-and-run-the-gui)).
- **Windows: `LINK : fatal error LNK1104: cannot open file 'Sonora.exe'`** — a running Sonora
  instance is locking the exe. The scripts close it automatically before building; if you see
  this, close Sonora and re-run.
- **Windows: CMake configure fails on PortAudio** — vcpkg wasn't found. Install it and run
  `vcpkg install portaudio:x64-windows`, then pass `-VcpkgRoot C:\path\to\vcpkg` to the script.
- **macOS: PortAudio not found** — `brew install portaudio` (or let `run.sh` do it).

---

## Packaging and the source of truth

- **Installers:** `scripts/win/build_installer.ps1` (→ Inno Setup `Sonora-Setup-x64.exe`) and
  `scripts/mac/build_pkg.sh` (→ `.pkg`). These bundle Python + engines + tracked resources and
  drive the venv/content provisioning at install time — which is why end users never do the
  manual steps above.
- **The authoritative, always-current build recipe** for both platforms is the CI workflow at
  [.github/workflows/release.yml](.github/workflows/release.yml) (the `macos` and `windows`
  jobs). If anything here drifts, that file is ground truth.

See the [repository layout](README.md#developing) in the README for a map of the tree.
