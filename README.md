# Sonora

Sonora is a macOS and Windows desktop DAW for turning your voice into instruments. Sing or
hum a part, and Sonora detects the pitches and re-synthesizes them as a real
instrument — pianos, synths, basses, drums, and more — with a multi-track,
FL-Studio-style editor for layering, per-clip effects, and playback.

---

## Install

### Option A — Download the installer (recommended, Apple Silicon)

1. Go to the [**Releases**](https://github.com/RyanSierra06/Sonora-Voice-to-Instrument/releases) page
   and download `Sonora-macOS-arm64.pkg`.
2. Double-click it to run the installer. The **first time**, macOS may say it's
   from an "unidentified developer" (Sonora isn't notarized yet) — see
   [Gatekeeper](#gatekeeper--unidentified-developer) for the one-time approval.
   Then just click through the installer (Continue → Install).
3. The installer places Sonora in your Applications folder
   (`/Applications/Sonora.app`) and automatically sets up its audio engine under
   `~/Library/Application Support/Sonora`, downloading roughly 1–2 GB of
   instruments and soundfonts. This runs while the installer's progress bar shows
   "Running package scripts", so give it a few minutes.
4. Launch **Sonora** from Applications or the Dock — it opens with no warning, and
   never needs rebuilding.

> The installer is for **Apple Silicon (arm64)** Macs. On an Intel Mac, use
> Option B.

### Windows — Download the installer (recommended, 64-bit)

1. Go to the [**Releases**](https://github.com/RyanSierra06/Sonora-Voice-to-Instrument/releases) page
   and download `Sonora-Setup-x64.exe`.
2. Run it. The **first time**, Windows **SmartScreen** may say *"Windows protected
   your PC"* (Sonora isn't code-signed yet) — see
   [SmartScreen](#smartscreen--windows-protected-your-pc) for the one-time approval.
   Then click through the installer.
3. The installer places Sonora under `%LOCALAPPDATA%\Programs\Sonora` and
   automatically sets up its audio engine under `%APPDATA%\Sonora`, downloading
   roughly 1–2 GB of instruments and soundfonts (this runs at the end of the
   install, so give it a few minutes; you can untick it and it will be fetched
   later). A bundled Python and FluidSynth are included — nothing else to install.
4. Launch **Sonora** from the Start menu or Desktop shortcut.

### Option B — Build and install from source

Works on both Apple Silicon and Intel. Requires the Xcode Command Line Tools
(`xcode-select --install`) and [Homebrew](https://brew.sh).

```bash
git clone https://github.com/RyanSierra06/Sonora-Voice-to-Instrument.git Sonora
cd Sonora
scripts/mac/install.sh
```

The script builds the app, installs it to `/Applications`, sets up the Python
audio backend and its virtual environment, and downloads the instrument
content. When it finishes you can delete the clone; Sonora runs on its own.

### Gatekeeper — "unidentified developer"

Sonora isn't notarized by Apple yet (that requires a paid Apple Developer
account), so the first time you open the downloaded `.pkg`, macOS shows *"Apple
could not verify … is free of malware."* This is expected — approve it once, no
Terminal needed:

1. In that dialog, click **Done** (not "Move to Trash").
2. Open the Apple menu () → **System Settings** → **Privacy & Security**, and
   scroll down to the **Security** section. You'll see *"Sonora-macOS-arm64.pkg
   was blocked…"* — click **Open Anyway** and confirm with your password/Touch ID.
3. Double-click `Sonora-macOS-arm64.pkg` again and click **Open** — the installer
   runs.

You only do this once, for the installer. The **installed app opens normally** —
the installer clears the download flag on `/Applications/Sonora.app` for you.
Removing even this one step would require Apple notarization (a paid Apple
Developer account).

### SmartScreen — "Windows protected your PC"

Sonora's Windows installer isn't code-signed yet, so the first time you run
`Sonora-Setup-x64.exe`, Windows **SmartScreen** may show *"Windows protected your
PC"* with *"Publisher: Unknown publisher."* This is expected for a new,
independently distributed app — SmartScreen flags anything it hasn't yet built a
download reputation for; it is **not** a virus warning. It's the exact Windows
equivalent of the macOS Gatekeeper prompt above. Approve it once:

1. In that dialog, click **More info**.
2. Click **Run anyway**.
3. The installer runs normally.

You only do this once, for the installer. The installed app launches normally
from the Start menu — with the Sonora icon on the taskbar — and never shows the
prompt again.

**Why it's here (and how it could go away):** SmartScreen only trusts installers
that are either signed by a certificate from a recognized authority or have earned
a download reputation over time. The one-time approval exists because Sonora ships
neither yet:

- A paid **Authenticode** certificate (or Microsoft's **Azure Trusted Signing**,
  ~\$10/month with organization validation) removes the "Unknown publisher" label.
- The only genuinely **free** route is the **[SignPath Foundation](https://signpath.org/)**
  open-source code-signing program — it requires an application and OSS-eligibility
  review, and a fresh certificate can still warn until reputation accrues.

Until one of those is in place, the **More info → Run anyway** step is the intended,
safe way in.

---

## Uninstall

**macOS:**

```bash
scripts/mac/uninstall.sh            # remove the app and its audio engine
scripts/mac/uninstall.sh --purge    # also remove saved settings
```

If you deleted the clone, the same script lives at
`~/Library/Application Support/Sonora/scripts/mac/uninstall.sh`.

**Windows:** open **Settings → Apps → Installed apps** (or the classic *Add or
Remove Programs*), find **Sonora**, and choose **Uninstall**. The uninstaller
removes both the program under `%LOCALAPPDATA%\Programs\Sonora` and the audio
engine and downloaded content under `%APPDATA%\Sonora`.

On either platform, your projects in `Documents\Sonora` (Windows) or
`~/Documents/Sonora` (macOS) are never touched.

---

## Adding your own instruments and FX clips

Both libraries are drop-in — your additions show up in an "Imported" section of
the relevant menu.

- **Instruments** — drop an SFZ instrument folder (or a `.sf2` file) into the
  installed instruments folder:
  `~/Library/Application Support/Sonora/resources/instruments/custom/`.
  It appears the next time you open the instrument dropdown (no restart needed).
- **FX clips** — the built-in FX clips are bundled inside the app. To add your
  own to an installed copy, drop `.wav` files into
  `/Applications/Sonora.app/Contents/Resources/fxclips/custom/`.

When developing from a clone, the same folders live at
`resources/instruments/custom/` and `resources/fxclips/custom/` (FX clips need a
rebuild via `scripts/mac/run.sh` so they get copied into the bundle). See the
`README.md` inside each `custom/` folder for details.

---

## Developing

New to the codebase? See **[DEVELOPMENT.md](DEVELOPMENT.md)** for a complete local
setup guide — prerequisites, building the GUI, setting up the Python backend venv
(required for voice→instrument conversion), and provisioning instrument content.

Build and launch from the clone without installing:

```bash
scripts/mac/run.sh            # incremental build + launch
scripts/mac/run.sh clean      # full rebuild from scratch
```

`run.sh` checks dependencies, downloads JUCE (8.0) into `modules/juce` if
needed, builds the app, and launches it. It uses the backend and virtual
environment inside the clone (`src/backend/.venv`), so a running clone takes
precedence over any installed copy. Requirements: CMake 3.21+, a C++20 compiler,
and PortAudio (auto-installed via Homebrew on macOS).

On **Windows** use the PowerShell wrappers (the analogue of `run.sh`/`build.sh`):

```powershell
scripts\win\run.ps1            # incremental build + launch
scripts\win\run.ps1 clean      # full rebuild from scratch, then launch
scripts\win\build.ps1          # build only (no launch)
```

They clone JUCE (8.0) into `modules\juce` if needed, import the MSVC x64 dev
environment automatically (so a plain PowerShell works — a Developer prompt isn't
required), ensure PortAudio via vcpkg, configure (Ninja, falling back to the Visual
Studio 2022 generator), and build/launch the GUI app. Requirements: Visual Studio
2022 (Desktop development with C++), CMake 3.21+, and PortAudio via
[vcpkg](https://vcpkg.io) (`vcpkg install portaudio:x64-windows`; pass `-VcpkgRoot`
if it isn't auto-detected). The scripts build the GUI app only — pass `-Full` to
also build `vst_render`.

Equivalent manual build, from the repo root in a Developer PowerShell:

```powershell
git clone --depth 1 --branch 8.0.12 https://github.com/juce-framework/JUCE.git modules/juce
cmake -B build -G Ninja "-DCMAKE_TOOLCHAIN_FILE=$env:VCPKG_INSTALLATION_ROOT/scripts/buildsystems/vcpkg.cmake" -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel --target Sonora SonoraResources vst_render
```

Then run `build\Sonora_artefacts\Release\Sonora.exe`, and use
`scripts/win/build_installer.ps1` to package the installer. The authoritative,
always-current build recipe for both platforms is the CI workflow at
[.github/workflows/release.yml](.github/workflows/release.yml) (the `macos` and
`windows` jobs).

Repository layout:

```
Sonora/
├── CMakeLists.txt        build configuration (JUCE + PortAudio + signalsmith)
├── modules/              JUCE (cloned on demand) + vendored signalsmith DSP
├── resources/            FX clips, instruments, soundfonts, plugins, app icon
├── scripts/              build/run + install/uninstall + packaging + setup_*.sh
│   ├── mac/              macOS/bash scripts: install.sh (build-from-source
│   │                     installer), uninstall.sh, build_pkg.sh (.pkg builder),
│   │                     run.sh + build.sh (developer build/launch), setup_*.sh
│   ├── pkg/              .pkg postinstall + per-user setup
│   ├── win/              Windows scripts: run.ps1 + build.ps1 (developer
│   │                     build/launch), installer + content (install_common.ps1)
│   └── lib/              shared, idempotent install logic (install_common.sh)
├── installer/           Windows Inno Setup script (Sonora.iss)
├── src/
│   ├── frontend/         C++ JUCE app (the DAW GUI)
│   └── backend/          Python voice→instrument pipeline (cli/ + pipeline/)
└── tools/                vst_render CLI host + app-icon generator
```

For higher-accuracy pitch detection, the backend can optionally use PyTorch
trackers (torchcrepe/torchfcpe). These are not in `requirements.txt` — the
pipeline runs fine without them (classical pYIN path) and installs stay small.

---

## License

Provided as-is for personal, educational, and non-commercial use — see
[LICENSE](LICENSE) for the full terms. Bundled/downloaded third-party content
(JUCE, signalsmith DSP, FreePats, FluidR3, Surge XT, Dragonfly Reverb, sfizz)
retains its respective license; see `modules/README.md` and the setup scripts
under `scripts/`.
