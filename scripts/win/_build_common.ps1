<#
Shared helpers for the Windows developer build/run scripts (build.ps1 + run.ps1) —
the analogue of scripts/mac/build.sh + run.sh, following the authoritative recipe in
the CI workflow (.github/workflows/release.yml, `windows` job) and README.

Dot-sourced by build.ps1 and run.ps1; not meant to be run directly. All functions and
$RepoRoot land in the caller's scope (dot-sourcing shares scope).

Prereqs on the machine:
  * Visual Studio 2022 with "Desktop development with C++" (gives cl, and Ninja via the
    "C++ CMake tools" component). These scripts import the MSVC x64 dev environment
    automatically, so a plain PowerShell works — a Developer PowerShell isn't required.
  * CMake 3.21+ and git on PATH.
  * PortAudio via vcpkg (vcpkg install portaudio:x64-windows). If vcpkg is found we
    offer to install it for you.
#>

$ErrorActionPreference = 'Stop'

# Repo root = two levels up from scripts/win (this file's directory).
$RepoRoot = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path

function Info($m) { Write-Host "[i] $m" -ForegroundColor Cyan }
function Ok($m)   { Write-Host "[+] $m" -ForegroundColor Green }
function Warn($m) { Write-Host "[!] $m" -ForegroundColor Yellow }
function Die($m)  { Write-Host "[x] $m" -ForegroundColor Red; exit 1 }

# --- JUCE --------------------------------------------------------------------
# Mirror build.sh: use the modules/juce submodule if present, else clone the pinned tag.
function Initialize-Juce {
    param([string]$JuceRef = '8.0.12')

    $probe = Join-Path $RepoRoot 'modules\juce\modules\juce_audio_basics'
    if (Test-Path $probe) { Ok 'Found JUCE at modules\juce'; return }

    if (-not (Get-Command git -ErrorAction SilentlyContinue)) {
        Die 'git not found on PATH - install Git, or clone JUCE manually into modules\juce.'
    }

    Warn "JUCE not found - cloning JUCE $JuceRef into modules\juce (one-time, ~1 min)..."
    $modules = Join-Path $RepoRoot 'modules'
    New-Item -ItemType Directory -Force -Path $modules | Out-Null
    $dest = Join-Path $modules 'juce'
    if (-not (Test-Path (Join-Path $dest '.git'))) {
        git clone --depth 1 --branch $JuceRef https://github.com/juce-framework/JUCE.git $dest
        if ($LASTEXITCODE -ne 0) { Die "JUCE clone failed. Clone it manually: git clone --depth 1 --branch $JuceRef https://github.com/juce-framework/JUCE.git modules\juce" }
    }
    if (-not (Test-Path $probe)) { Die 'JUCE clone looks incomplete (missing modules\juce\modules\juce_audio_basics).' }
    Ok 'JUCE cloned'
}

# --- MSVC toolchain ----------------------------------------------------------
# Latest VS install with the C++ x64 toolset (cached). $null if none.
$script:VsInstallPath = $null
function Get-VsInstallPath {
    if ($script:VsInstallPath) { return $script:VsInstallPath }
    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
    if (-not (Test-Path $vswhere)) { return $null }
    $vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
    if ($vs) { $script:VsInstallPath = $vs }
    return $script:VsInstallPath
}

# Put cl (and VS's Ninja) on PATH by importing the x64 vcvarsall environment, unless
# we're already in a Developer prompt. Returns $true if cl is available afterwards.
function Import-MsvcEnv {
    if (Get-Command cl.exe -ErrorAction SilentlyContinue) { return $true }

    $vs = Get-VsInstallPath
    if (-not $vs) { return $false }
    $vcvars = Join-Path $vs 'VC\Auxiliary\Build\vcvarsall.bat'
    if (-not (Test-Path $vcvars)) { return $false }

    Info 'Importing MSVC x64 developer environment (vcvarsall)...'
    # Run vcvarsall (swallow its banner), then `set` to dump the resulting env; copy each
    # var into this process. Same technique the CI uses to export the dev env.
    $lines = cmd /c "`"$vcvars`" x64 > nul 2>&1 && set"
    foreach ($line in $lines) {
        if ($line -match '^([^=]+)=(.*)$') {
            [Environment]::SetEnvironmentVariable($Matches[1], $Matches[2], 'Process')
        }
    }
    return [bool](Get-Command cl.exe -ErrorAction SilentlyContinue)
}

# Ensure cmake + ninja are runnable. Falls back to the copies VS bundles with the
# "C++ CMake tools for Windows" component when they aren't already on PATH (common when
# CMake wasn't installed standalone). Dies if cmake still can't be found.
function Initialize-CMake {
    $vs = Get-VsInstallPath
    if (-not (Get-Command cmake.exe -ErrorAction SilentlyContinue) -and $vs) {
        $cmBin = Join-Path $vs 'Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin'
        if (Test-Path (Join-Path $cmBin 'cmake.exe')) {
            $env:PATH = "$cmBin;$env:PATH"
            Info "Using Visual Studio-bundled CMake"
        }
    }
    if (-not (Get-Command ninja.exe -ErrorAction SilentlyContinue) -and $vs) {
        $njDir = Join-Path $vs 'Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja'
        if (Test-Path (Join-Path $njDir 'ninja.exe')) {
            $env:PATH = "$njDir;$env:PATH"
            Info "Using Visual Studio-bundled Ninja"
        }
    }
    if (-not (Get-Command cmake.exe -ErrorAction SilentlyContinue)) {
        Die 'CMake not found. Install CMake 3.21+ (https://cmake.org) or the "C++ CMake tools for Windows" component in the Visual Studio Installer.'
    }
}

# --- vcpkg / PortAudio -------------------------------------------------------
# Locate a vcpkg.cmake toolchain file so CMake can find PortAudio (x64-windows).
function Get-VcpkgToolchain {
    param([string]$VcpkgRoot)

    $cands = @()
    if ($VcpkgRoot)                     { $cands += $VcpkgRoot }
    if ($env:VCPKG_INSTALLATION_ROOT)   { $cands += $env:VCPKG_INSTALLATION_ROOT }
    if ($env:VCPKG_ROOT)                { $cands += $env:VCPKG_ROOT }
    $vc = Get-Command vcpkg -ErrorAction SilentlyContinue
    if ($vc)                            { $cands += (Split-Path $vc.Source) }
    if ($env:USERPROFILE)               { $cands += (Join-Path $env:USERPROFILE 'vcpkg') }
    $cands += 'C:\vcpkg'
    $cands += 'C:\dev\vcpkg'

    # Resolve candidates to existing vcpkg.cmake toolchain files.
    $found = @()
    foreach ($r in $cands) {
        if ($r) {
            $tc = Join-Path $r 'scripts\buildsystems\vcpkg.cmake'
            if (Test-Path $tc) { $found += (Resolve-Path $tc).Path }
        }
    }
    if ($found.Count -eq 0) { return $null }

    # Prefer a vcpkg whose installed tree already has PortAudio (x64-windows), so a real
    # classic-mode root (e.g. the user's %USERPROFILE%\vcpkg) wins over an empty,
    # manifest-only one (the Visual Studio-bundled vcpkg, which can't classic-install).
    foreach ($tc in $found) {
        $root = Split-Path (Split-Path (Split-Path $tc))
        if (Test-Path (Join-Path $root 'installed\x64-windows\lib\portaudio.lib')) { return $tc }
    }
    return $found[0]
}

# Ensure PortAudio (x64-windows) is built in vcpkg; install it if missing. Best-effort:
# without vcpkg we let CMake's find_library try (works if PortAudio is installed elsewhere).
function Initialize-PortAudio {
    param([string]$VcpkgToolchain)

    if (-not $VcpkgToolchain) {
        Warn 'vcpkg not found - CMake will fall back to find_library for PortAudio.'
        Warn 'If configure fails on PortAudio: install vcpkg, then `vcpkg install portaudio:x64-windows`,'
        Warn 'and re-run with -VcpkgRoot <path-to-vcpkg>.'
        return
    }

    # toolchain = <root>\scripts\buildsystems\vcpkg.cmake  ->  root is three levels up.
    $root = Split-Path (Split-Path (Split-Path $VcpkgToolchain))
    $lib  = Join-Path $root 'installed\x64-windows\lib\portaudio.lib'
    if (Test-Path $lib) { Ok 'PortAudio present (vcpkg x64-windows)'; return }

    $vcpkgExe = Join-Path $root 'vcpkg.exe'
    if (-not (Test-Path $vcpkgExe)) { $vcpkgExe = 'vcpkg' }
    Warn 'PortAudio not installed - running: vcpkg install portaudio:x64-windows (one-time)...'
    & $vcpkgExe install portaudio:x64-windows
    if ($LASTEXITCODE -ne 0) {
        Warn 'vcpkg install portaudio:x64-windows failed (a manifest-only vcpkg, e.g. the VS-bundled one, cannot classic-install).'
        Warn 'Set up a classic vcpkg and install PortAudio, then re-run:'
        Warn '  git clone https://github.com/microsoft/vcpkg "$env:USERPROFILE\vcpkg"'
        Warn '  & "$env:USERPROFILE\vcpkg\bootstrap-vcpkg.bat"'
        Warn '  & "$env:USERPROFILE\vcpkg\vcpkg.exe" install portaudio:x64-windows'
        Warn 'Continuing - CMake will still try find_library in case PortAudio is available elsewhere.'
        return
    }
    Ok 'PortAudio installed'
}

# --- configure / build -------------------------------------------------------
# Configure only when needed (no cache) or when forced. Prefers Ninja (matches CI); falls
# back to the Visual Studio 2022 generator when Ninja/cl aren't available.
function Invoke-SonoraConfigure {
    param(
        [string]$BuildDir,
        [string]$VcpkgToolchain,
        [bool]$UseNinja
    )

    $cmakeArgs = @('-S', $RepoRoot, '-B', $BuildDir)
    if ($UseNinja) {
        $cmakeArgs += @('-G', 'Ninja',
                        '-DCMAKE_BUILD_TYPE=Release',
                        '-DCMAKE_C_COMPILER=cl', '-DCMAKE_CXX_COMPILER=cl')
    } else {
        $cmakeArgs += @('-G', 'Visual Studio 17 2022', '-A', 'x64')
    }
    if ($VcpkgToolchain) { $cmakeArgs += "-DCMAKE_TOOLCHAIN_FILE=$VcpkgToolchain" }

    Info ("Configuring: cmake " + ($cmakeArgs -join ' '))
    & cmake @cmakeArgs
    if ($LASTEXITCODE -ne 0) {
        Die 'CMake configure failed. If it is about PortAudio, install it via vcpkg (see messages above).'
    }
    Ok 'CMake configured'
}

# Build the requested targets. --config Release is a no-op for Ninja and selects Release
# for the multi-config VS generator, so it is safe to always pass.
function Invoke-SonoraBuild {
    param(
        [string]$BuildDir,
        [string[]]$Targets
    )

    $cmakeArgs = @('--build', $BuildDir, '--config', 'Release', '--parallel')
    if ($Targets -and $Targets.Count -gt 0) {
        $cmakeArgs += '--target'
        $cmakeArgs += $Targets
    }
    Info ("Building: cmake " + ($cmakeArgs -join ' '))
    & cmake @cmakeArgs
    if ($LASTEXITCODE -ne 0) { Die 'Build failed - see the compiler output above.' }
    Ok 'Build complete'
}

# Close any running Sonora instance BEFORE building. Windows locks a running executable's
# file, so the linker can't overwrite Sonora.exe while it's open (LNK1104) — unlike macOS,
# which happily relinks over a running binary. Tries a graceful window close first (lets the
# app run its quick-save on quit), then force-stops as a last resort. No-op if nothing runs.
function Stop-SonoraInstance {
    $procs = Get-Process Sonora -ErrorAction SilentlyContinue
    if (-not $procs) { return }

    Info 'Closing a running Sonora instance (so the build can relink Sonora.exe)...'
    foreach ($p in $procs) { $null = $p.CloseMainWindow() }
    for ($i = 0; $i -lt 20; $i++) {
        Start-Sleep -Milliseconds 250
        if (-not (Get-Process Sonora -ErrorAction SilentlyContinue)) { break }
    }
    $still = Get-Process Sonora -ErrorAction SilentlyContinue
    if ($still) { Warn 'Graceful close timed out - force-stopping'; $still | Stop-Process -Force -ErrorAction SilentlyContinue }
    Start-Sleep -Milliseconds 400   # let the OS release the exe file lock before linking
}

# JUCE links the app to build\Sonora_artefacts\Release\Sonora.exe (both generators); fall
# back to a recursive search so a different layout still resolves.
function Find-SonoraExe {
    param([string]$BuildDir)

    $primary = Join-Path $BuildDir 'Sonora_artefacts\Release\Sonora.exe'
    if (Test-Path $primary) { return $primary }
    $hit = Get-ChildItem -Path $BuildDir -Recurse -Filter 'Sonora.exe' -ErrorAction SilentlyContinue |
           Select-Object -First 1
    if ($hit) { return $hit.FullName }
    return $null
}

# Decide the generator + prepare the toolchain env. Returns a hashtable the callers use.
# Reuses an already-configured build dir's generator (skips reconfigure) to avoid a
# "generator mismatch" error; a clean build wipes the dir so this starts fresh.
function Initialize-SonoraToolchain {
    param([string]$BuildDir, [string]$VcpkgRoot, [bool]$NoNinja)

    Initialize-Juce

    $haveCl = Import-MsvcEnv
    Initialize-CMake   # ensure cmake + ninja are on PATH (VS-bundled fallback)
    $haveNinja = [bool](Get-Command ninja -ErrorAction SilentlyContinue)
    $useNinja  = ($haveCl -and $haveNinja -and -not $NoNinja)

    if ($haveCl)      { Ok 'MSVC x64 toolchain ready (cl on PATH)' }
    elseif (-not (Test-Path (Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'))) {
        Die 'Visual Studio not found. Install Visual Studio 2022 with "Desktop development with C++".'
    } else {
        Warn 'cl not on PATH - will use the Visual Studio 2022 CMake generator (MSBuild sets up its own env).'
    }
    if ($useNinja) { Ok 'Using Ninja generator (matches CI)' } else { Info 'Using Visual Studio 2022 generator' }

    $tc = Get-VcpkgToolchain -VcpkgRoot $VcpkgRoot
    if ($tc) { Ok "vcpkg toolchain: $tc" }
    Initialize-PortAudio -VcpkgToolchain $tc

    return @{ UseNinja = $useNinja; Toolchain = $tc }
}
