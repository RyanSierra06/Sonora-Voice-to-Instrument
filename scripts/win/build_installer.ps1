<#
Windows analogue of scripts/mac/build_pkg.sh. Assembles the installer payload from a
completed build and compiles installer\Sonora.iss into dist\Sonora-Setup-x64.exe.

Like the macOS .pkg, the venv is NOT shipped (built on the target machine) and the
large instrument/soundfont content is downloaded by the post-install step — only
the app, engines, bundled Python/FluidSynth/ffmpeg, tracked resources, and scripts
ride in the installer.

Run after CMake has built Sonora.exe + vst_render.exe (and, ideally, sfizz_render.exe).

Params (CI passes explicit paths; sensible local defaults otherwise):
  -ArtefactsDir  Dir containing Sonora.exe (+ its DLLs). Default: build\Sonora_artefacts\Release
  -PythonDir     Bundled CPython 3.12 dir (contains python.exe). Required to ship a working venv.
  -FluidSynthDir Dir containing fluidsynth.exe (+ DLLs).
  -FfmpegDir     Dir containing ffmpeg.exe / ffprobe.exe.
  -OutputDir     Where the setup .exe is written. Default: dist
#>
[CmdletBinding()]
param(
    [string]$ArtefactsDir,
    [string]$PythonDir,
    [string]$FluidSynthDir,
    [string]$FfmpegDir,
    [string]$OutputDir
)
$ErrorActionPreference = 'Stop'

$RepoRoot = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
function Info($m) { Write-Host "[i] $m" -ForegroundColor Cyan }
function Warn($m) { Write-Host "[!] $m" -ForegroundColor Yellow }
function Die($m)  { Write-Host "[x] $m" -ForegroundColor Red; exit 1 }

if (-not $ArtefactsDir) {
    $ArtefactsDir = Join-Path $RepoRoot 'build\Sonora_artefacts\Release'
    if (-not (Test-Path (Join-Path $ArtefactsDir 'Sonora.exe'))) {
        $ArtefactsDir = Join-Path $RepoRoot 'build\Sonora_artefacts'
    }
}
if (-not $OutputDir) { $OutputDir = Join-Path $RepoRoot 'dist' }

# --- version from CMakeLists.txt ----------------------------------------------
$version = '0.1'
$m = Select-String -Path (Join-Path $RepoRoot 'CMakeLists.txt') -Pattern 'project\(Sonora VERSION ([0-9.]+)' | Select-Object -First 1
if ($m) { $version = $m.Matches[0].Groups[1].Value }
Info "Assembling Sonora Windows installer (x64, v$version) ..."

# --- locate build outputs -----------------------------------------------------
$exe = Join-Path $ArtefactsDir 'Sonora.exe'
if (-not (Test-Path $exe)) { Die "Sonora.exe not found at $exe. Build it first (cmake --build)." }
$vst = Join-Path $RepoRoot 'src\backend\bin\vst_render.exe'
if (-not (Test-Path $vst)) { Die "src\backend\bin\vst_render.exe missing. Build the vst_render target first." }
$sfizz = Join-Path $RepoRoot 'src\backend\bin\sfizz_render.exe'
if (-not (Test-Path $sfizz)) { Warn "sfizz_render.exe missing - packaging without the sfizz engine (SoundFont fallback)." }

# --- assemble staging tree ----------------------------------------------------
$stage = Join-Path $RepoRoot 'dist\winstage'
if (Test-Path $stage) { Remove-Item -Recurse -Force $stage }
New-Item -ItemType Directory -Force -Path $stage | Out-Null

# App exe + all DLLs beside it (vcpkg app-local deploy drops portaudio.dll etc. here).
Copy-Item -Force $exe $stage
Get-ChildItem -Path $ArtefactsDir -Filter '*.dll' -ErrorAction SilentlyContinue | Copy-Item -Destination $stage -Force

# Runtime resources next to the exe (fxclips is the only runtime-read pack on Windows).
$fx = Join-Path $RepoRoot 'resources\fxclips'
if (Test-Path $fx) {
    $fxDst = Join-Path $stage 'resources\fxclips'
    New-Item -ItemType Directory -Force -Path (Split-Path $fxDst) | Out-Null
    robocopy $fx $fxDst /E /NFL /NDL /NJH /NJS /NP | Out-Null
}

# Bundled CPython 3.12 (self-contained; the venv is built from it on the target).
if ($PythonDir -and (Test-Path (Join-Path $PythonDir 'python.exe'))) {
    robocopy $PythonDir (Join-Path $stage 'python') /E /NFL /NDL /NJH /NJS /NP | Out-Null
} else {
    Warn "No bundled Python provided (-PythonDir); the installer will rely on a system py launcher."
}

# Native helper tools -> {app}\bin\<tool>\ (install_common.ps1 copies them to %APPDATA%\Sonora\bin).
if ($FluidSynthDir -and (Test-Path $FluidSynthDir)) {
    robocopy $FluidSynthDir (Join-Path $stage 'bin\fluidsynth') /E /NFL /NDL /NJH /NJS /NP | Out-Null
} else { Warn "No FluidSynth provided (-FluidSynthDir); Windows has no system FluidSynth, so synthesis will fail without it." }
if ($FfmpegDir -and (Test-Path $FfmpegDir)) {
    robocopy $FfmpegDir (Join-Path $stage 'bin\ffmpeg') /E /NFL /NDL /NJH /NJS /NP | Out-Null
} else { Warn "No ffmpeg provided (-FfmpegDir); non-WAV imports will be unavailable." }

# --- payload (synced to %APPDATA%\Sonora post-install) ------------------------
$payload = Join-Path $stage 'payload'
# Backend code + engines (bin ships; venv/caches/scratch do not).
robocopy (Join-Path $RepoRoot 'src\backend') (Join-Path $payload 'src\backend') /E /NFL /NDL /NJH /NJS /NP `
    /XD ".venv" "__pycache__" "build_engine" "output" | Out-Null
# Tracked resources only (large content is downloaded post-install).
Push-Location $RepoRoot
$tracked = (& git ls-files resources) 2>$null
Pop-Location
foreach ($f in $tracked) {
    if (-not $f) { continue }
    $src = Join-Path $RepoRoot ($f -replace '/', '\')
    $dst = Join-Path $payload ($f -replace '/', '\')
    New-Item -ItemType Directory -Force -Path (Split-Path $dst) | Out-Null
    Copy-Item -Force $src $dst
}
# Scripts (setup_*.sh + win\*.ps1 + lib\) — self-anchor to the install root.
robocopy (Join-Path $RepoRoot 'scripts') (Join-Path $payload 'scripts') /E /NFL /NDL /NJH /NJS /NP `
    /XD "__pycache__" | Out-Null
# tools/ (SFZ converters used by setup_instruments_sampled.ps1).
robocopy (Join-Path $RepoRoot 'tools') (Join-Path $payload 'tools') *.py /NFL /NDL /NJH /NJS /NP | Out-Null

# --- MSVC C runtime -------------------------------------------------------------
# The build uses the dynamic CRT (vcruntime140*.dll / msvcp140*.dll), and a fresh
# Windows box has no VC++ redistributable. App-local copies go beside every exe we
# ship (an exe's own directory is first in the DLL search path): Sonora.exe at the
# stage root, the render engines in payload\src\backend\bin, and fluidsynth.
$crtDir = Get-ChildItem `
    "C:\Program Files\Microsoft Visual Studio\*\*\VC\Redist\MSVC\*\x64\Microsoft.VC14?.CRT", `
    "C:\Program Files (x86)\Microsoft Visual Studio\*\*\VC\Redist\MSVC\*\x64\Microsoft.VC14?.CRT" `
    -Directory -ErrorAction SilentlyContinue | Sort-Object FullName | Select-Object -Last 1
if ($crtDir) {
    foreach ($dst in @($stage, (Join-Path $payload 'src\backend\bin'), (Join-Path $stage 'bin\fluidsynth'))) {
        if (Test-Path $dst) { Copy-Item -Force (Join-Path $crtDir.FullName '*.dll') $dst }
    }
    Info "Bundled MSVC CRT ($($crtDir.Name)) beside Sonora.exe, the engines, and fluidsynth."
} else {
    Warn "MSVC CRT redist dir not found - a fresh Windows without the VC++ redist may fail to start."
}

# --- sanity -------------------------------------------------------------------
foreach ($req in @(
    (Join-Path $stage 'Sonora.exe'),
    (Join-Path $payload 'src\backend\cli\cli_convert.py'),
    (Join-Path $payload 'src\backend\bin\vst_render.exe'),
    (Join-Path $payload 'scripts\win\install_common.ps1')
)) {
    if (-not (Test-Path $req)) { Die "payload is missing: $req" }
}

# --- compile the installer ----------------------------------------------------
$iscc = Get-Command iscc -ErrorAction SilentlyContinue
if (-not $iscc) {
    $cand = "${env:ProgramFiles(x86)}\Inno Setup 6\ISCC.exe"
    if (Test-Path $cand) { $iscc = $cand } else { Die "Inno Setup (ISCC.exe) not found. choco install innosetup." }
} else { $iscc = $iscc.Source }

New-Item -ItemType Directory -Force -Path $OutputDir | Out-Null
Info "Compiling installer with Inno Setup ..."
& $iscc "/DAppVersion=$version" "/DStageDir=$stage" "/DOutputDir=$OutputDir" (Join-Path $RepoRoot 'installer\Sonora.iss')
if ($LASTEXITCODE -ne 0) { Die "Inno Setup compile failed." }

$setup = Join-Path $OutputDir 'Sonora-Setup-x64.exe'
if (-not (Test-Path $setup)) { Die "expected $setup was not produced." }
Info "Built $setup"
"{0:N1} MB" -f ((Get-Item $setup).Length / 1MB) | ForEach-Object { Write-Host "  size: $_" }
exit 0
