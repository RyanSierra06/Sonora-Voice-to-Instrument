<#
Shared Windows install logic for Sonora — the PowerShell analogue of
scripts/lib/install_common.sh. Invoked by the Inno Setup installer's post-install
[Run] step (and re-runnable by hand to repair an install).

The installed layout mirrors the repo so the Python backend's relative-path
assumptions hold (synthesizer.py walks up to find resources/ and bin/):

  %APPDATA%\Sonora\
    ├── src\backend\        cli_*.py + pipeline\ + .venv\ + bin\ (vst_render.exe, sfizz_render.exe)
    ├── resources\          soundfonts, instruments, plugins, fxclips
    ├── scripts\            setup_*.sh + win\*.ps1 + lib\
    └── bin\                fluidsynth.exe (+DLLs), ffmpeg.exe, ffprobe.exe

The C++ app finds this via resolver "Stage 3" (userApplicationDataDirectory =>
%APPDATA%\Sonora\src\backend; see VoiceToInstrument.cpp). Everything here is
idempotent and best-effort: a content-download hiccup degrades one feature but
never aborts the install.

Parameters:
  -Stage       Payload staging dir the installer laid down (contains src\backend,
               resources, scripts). Defaults to this script's ..\.. (repo/payload root).
  -ProgramDir  The install program dir ({app}) that holds the bundled python\,
               bin\fluidsynth\, bin\ffmpeg\. Defaults to -Stage's parent.
  -SkipContent Skip the large content downloads (used by CI's fast self-test).
#>
[CmdletBinding()]
param(
    [string]$Stage,
    [string]$ProgramDir,
    [switch]$SkipContent
)

$ErrorActionPreference = 'Stop'

# Silence the progress bar: in the installer's hidden Windows PowerShell 5.1, an active
# progress bar slows Invoke-WebRequest/Expand-Archive to a crawl on large files (the
# apparent "hang" during the content step). Downloads themselves prefer curl.exe (see
# _content_lib.ps1), but this covers any IWR/Expand-Archive fallback here.
$ProgressPreference = 'SilentlyContinue'

# Canonical install root. The compiled-in C++ resolver only looks here.
$InstallRoot = Join-Path $env:APPDATA 'Sonora'

# ---- logging -----------------------------------------------------------------
function Sonora-Info($m) { Write-Host "[i] $m" -ForegroundColor Cyan }
function Sonora-Ok($m)   { Write-Host "[+] $m" -ForegroundColor Green }
function Sonora-Warn($m) { Write-Host "[!] $m" -ForegroundColor Yellow }
function Sonora-Err($m)  { Write-Host "[x] $m" -ForegroundColor Red }

# SHA-256 of a file as lowercase hex, via .NET (no dependency on Get-FileHash, whose
# module doesn't autoload in the constrained PowerShell the installer's [Run] launches).
function Get-Sha256Hex($path) {
    $sha = [System.Security.Cryptography.SHA256]::Create()
    try {
        return ([System.BitConverter]::ToString($sha.ComputeHash([System.IO.File]::ReadAllBytes($path)))).Replace('-','').ToLower()
    } finally { $sha.Dispose() }
}

# Resolve default paths relative to this script if not passed.
$ScriptDir = Split-Path -Parent $MyInvocation.MyCommand.Path
if (-not $Stage) { $Stage = (Resolve-Path (Join-Path $ScriptDir '..\..')).Path }
if (-not $ProgramDir) { $ProgramDir = (Resolve-Path (Join-Path $Stage '..')).Path }

# ---- python selection --------------------------------------------------------
# numpy<2 (pinned in requirements.txt) has no wheels for Python 3.13+, so we must
# use a 3.10-3.12 interpreter. Prefer the bundled CPython 3.12 shipped in the
# installer; fall back to the py launcher, then a bare `python` if it's 3.10-3.12.
function Resolve-SonoraPython {
    $bundled = Join-Path $ProgramDir 'python\python.exe'
    if (Test-Path $bundled) {
        Sonora-Ok "Using bundled Python: $bundled ($(& $bundled --version 2>&1))"
        return $bundled
    }
    foreach ($v in '3.12', '3.11', '3.10') {
        $py = (Get-Command py -ErrorAction SilentlyContinue)
        if ($py) {
            $ok = $false
            try { & py "-$v" --version *> $null; $ok = ($LASTEXITCODE -eq 0) } catch {}
            if ($ok) {
                # Emit the concrete interpreter path so venv creation is deterministic.
                $exe = (& py "-$v" -c "import sys;print(sys.executable)").Trim()
                if ($exe) { Sonora-Ok "Using Python: $exe (py -$v)"; return $exe }
            }
        }
    }
    $generic = Get-Command python -ErrorAction SilentlyContinue
    if ($generic) {
        $inRange = $false
        try {
            & $generic.Source -c "import sys;raise SystemExit(0 if (3,10)<=sys.version_info[:2]<=(3,12) else 1)" *> $null
            $inRange = ($LASTEXITCODE -eq 0)
        } catch {}
        if ($inRange) { Sonora-Ok "Using Python: $($generic.Source)"; return $generic.Source }
    }
    Sonora-Err "No usable Python 3.10-3.12 found (bundled Python missing and no py launcher)."
    return $null
}

# ---- venv --------------------------------------------------------------------
# Create/refresh the venv at the install root. Idempotent via a requirements
# checksum stamp: unchanged requirements + a working import => skip.
function New-SonoraVenv {
    $backend = Join-Path $InstallRoot 'src\backend'
    $venv    = Join-Path $backend '.venv'
    $req     = Join-Path $backend 'pipeline\requirements.txt'
    $stamp   = Join-Path $venv '.requirements.sha256'
    $vpy     = Join-Path $venv 'Scripts\python.exe'
    if (-not (Test-Path $req)) { Sonora-Err "requirements.txt missing at $req"; return $false }
    $want = Get-Sha256Hex $req

    if ((Test-Path $vpy) -and (Test-Path $stamp) -and ((Get-Content $stamp -Raw).Trim() -eq $want)) {
        & $vpy -c "import librosa, pedalboard, numpy" *> $null
        if ($LASTEXITCODE -eq 0) { Sonora-Ok "Python environment already up to date - skipping."; return $true }
    }

    $py = Resolve-SonoraPython
    if (-not $py) { return $false }
    Sonora-Info "Creating Python environment (a few minutes on first run)..."
    if (Test-Path $venv) { Remove-Item -Recurse -Force $venv }
    & $py -m venv $venv
    if ($LASTEXITCODE -ne 0) { Sonora-Err "venv creation failed."; return $false }
    & $vpy -m pip install --upgrade pip *> $null
    $log = Join-Path $venv 'pip-install.log'
    & $vpy -m pip install -r $req *> $log
    if ($LASTEXITCODE -ne 0) {
        if (Test-Path $stamp) { Remove-Item -Force $stamp }
        Sonora-Err "pip install failed. Full log: $log"
        return $false
    }
    Set-Content -Path $stamp -Value $want -Encoding ascii
    Sonora-Ok "Python environment ready."
    return $true
}

# ---- payload copy ------------------------------------------------------------
# Copy backend code, resources, scripts, and native tools into the install root.
# robocopy is the Windows rsync: /MIR the backend source (prune stale .py) but
# preserve venv/output/bin; merge resources/scripts/bin (no delete).
function Sync-SonoraPayload {
    $srcBackend = Join-Path $Stage 'src\backend'
    if (-not (Test-Path $srcBackend)) { Sonora-Err "payload has no src\backend at: $Stage"; return $false }
    New-Item -ItemType Directory -Force -Path $InstallRoot | Out-Null
    Sonora-Info "Copying backend, resources, scripts, and tools to $InstallRoot ..."

    $dstBackend = Join-Path $InstallRoot 'src\backend'
    # Mirror backend code but never touch the venv/scratch/engine outputs or bin.
    robocopy $srcBackend $dstBackend /MIR /NFL /NDL /NJH /NJS /NP `
        /XD ".venv" "__pycache__" "build_engine" "output" "bin" | Out-Null
    # Engine binaries (vst_render.exe / sfizz_render.exe): merge, no delete.
    $srcBin = Join-Path $srcBackend 'bin'
    if (Test-Path $srcBin) {
        robocopy $srcBin (Join-Path $dstBackend 'bin') /E /NFL /NDL /NJH /NJS /NP | Out-Null
    }
    New-Item -ItemType Directory -Force -Path (Join-Path $dstBackend 'output') | Out-Null

    # Resources: merge, no delete (keep downloaded content + user drop-ins).
    $srcRes = Join-Path $Stage 'resources'
    if (Test-Path $srcRes) {
        robocopy $srcRes (Join-Path $InstallRoot 'resources') /E /NFL /NDL /NJH /NJS /NP | Out-Null
    }
    # Scripts: self-anchor to the install root.
    $srcScripts = Join-Path $Stage 'scripts'
    if (Test-Path $srcScripts) {
        robocopy $srcScripts (Join-Path $InstallRoot 'scripts') /E /NFL /NDL /NJH /NJS /NP | Out-Null
    }

    # Native tools bundled with the installer (fluidsynth, ffmpeg) -> %APPDATA%\Sonora\bin,
    # where synthesizer.py/pipeline.py resolve them (_REPO_ROOT\bin\<tool>.exe).
    $dstTools = Join-Path $InstallRoot 'bin'
    New-Item -ItemType Directory -Force -Path $dstTools | Out-Null
    foreach ($tool in 'fluidsynth', 'ffmpeg') {
        $tsrc = Join-Path $ProgramDir "bin\$tool"
        if (Test-Path $tsrc) {
            robocopy $tsrc $dstTools /E /NFL /NDL /NJH /NJS /NP | Out-Null
        }
    }
    Sonora-Ok "Payload copied."
    return $true
}

# ---- content downloads -------------------------------------------------------
# Run each setup_*.ps1 best-effort against the install root. Any single failure
# degrades one feature but never aborts the install; re-run to retry.
function Invoke-SonoraContent {
    $wdir = Join-Path $InstallRoot 'scripts\win'
    Sonora-Info "Downloading instruments, soundfonts, and plugins."
    Sonora-Info "This is the large step - expect 1-2 GB and several minutes."
    function Run-Setup($script, $label, [switch]$Loud) {
        $path = Join-Path $wdir $script
        if (-not (Test-Path $path)) { Sonora-Warn "$script missing - skipping $label."; return }
        Sonora-Info "-> $label ..."
        try {
            & powershell -NoProfile -ExecutionPolicy Bypass -File $path
            if ($LASTEXITCODE -eq 0) { Sonora-Ok "$label done." }
            elseif ($Loud) { Sonora-Warn "$label FAILED (this is the GM fallback voice; synthesis degrades). Re-run to retry." }
            else { Sonora-Warn "$label failed (feature degrades gracefully). Re-run to retry." }
        } catch {
            Sonora-Warn "$label errored: $($_.Exception.Message)"
        }
    }
    Run-Setup 'setup_soundfont.ps1'           'SoundFonts (GM fallback + drums)' -Loud
    Run-Setup 'setup_instruments.ps1'         'FreePats SFZ instruments'
    Run-Setup 'setup_instruments_hq.ps1'      'HQ instruments (Rhodes, Salamander piano)'
    Run-Setup 'setup_instruments_sampled.ps1' 'Sampled instruments'
    Run-Setup 'setup_plugins.ps1'             'VST3 synth plugins'
    Run-Setup 'setup_effects.ps1'             'Reverb effect plugin'
}

# ---- sfizz engine ------------------------------------------------------------
# On Windows the sfizz render engine is prebuilt by CI and shipped in the payload
# (src\backend\bin\sfizz_render.exe). If it somehow isn't present, warn and rely on
# the SoundFont fallback — we do NOT try to build it on the end-user's machine
# (that needs git+cmake+MSVC, which most users lack).
function Confirm-SonoraSfizz {
    $bin = Join-Path $InstallRoot 'src\backend\bin\sfizz_render.exe'
    if (Test-Path $bin) { Sonora-Ok "sfizz render engine present."; return }
    Sonora-Warn "sfizz_render.exe not bundled - the app uses the SoundFont engine instead."
}

# ---- main --------------------------------------------------------------------
# When dot-sourced (by another script), only the functions are defined. When run
# directly, execute the full per-user setup sequence. Everything is logged to a
# transcript (the installer runs this hidden) so failures can be diagnosed.
if ($MyInvocation.InvocationName -ne '.') {
    $log = Join-Path $env:TEMP 'sonora_install.log'
    try { Start-Transcript -Path $log -Force | Out-Null } catch {}
    $rc = 0
    try {
        Sonora-Info "Installing Sonora backend to $InstallRoot ..."
        Sonora-Info "Stage=$Stage  ProgramDir=$ProgramDir  SkipContent=$SkipContent"
        if (-not (Sync-SonoraPayload)) { Sonora-Err "payload copy failed"; $rc = 1 }
        elseif (-not (New-SonoraVenv)) { Sonora-Err "Python environment setup failed"; $rc = 1 }
        else {
            if (-not $SkipContent) { Invoke-SonoraContent }
            Confirm-SonoraSfizz
            Sonora-Ok "Backend setup complete."
        }
    } catch {
        Sonora-Err "install_common.ps1 failed: $($_.Exception.Message)"
        Sonora-Err $_.ScriptStackTrace
        $rc = 1
    }
    try { Stop-Transcript | Out-Null } catch {}
    exit $rc
}
