<#
build.ps1 — Windows analogue of scripts/mac/build.sh.

Finds/clones JUCE, ensures PortAudio (vcpkg), configures with CMake (Ninja + MSVC, or the
Visual Studio 2022 generator as a fallback), and builds the Sonora GUI app. Does NOT launch
it — use scripts/win/run.ps1 for build-and-launch.

Usage (from a normal or Developer PowerShell, anywhere):
  scripts\win\build.ps1                 # build the GUI app (Sonora + resources)
  scripts\win\build.ps1 -Clean          # wipe build\ first, full rebuild
  scripts\win\build.ps1 -Full           # also build vst_render (synth engine CLI)
  scripts\win\build.ps1 -VcpkgRoot C:\vcpkg
  scripts\win\build.ps1 -NoNinja        # force the Visual Studio generator

Only the GUI app is built here (enough to launch and verify the UI/icon). Actual
voice-to-instrument synthesis also needs the Python backend + engines, which the installer
(scripts/win/build_installer.ps1) provisions - out of scope for a quick dev build.
#>
[CmdletBinding()]
param(
    [switch]$Clean,
    [switch]$Full,
    [switch]$NoNinja,
    [string]$VcpkgRoot
)

$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot '_build_common.ps1')

Write-Host '=========================================='
Write-Host ' Building Sonora - Voice to Instrument (Windows)'
Write-Host '=========================================='
Write-Host ''

$buildDir = Join-Path $RepoRoot 'build'

if ($Clean -and (Test-Path $buildDir)) {
    Info 'Clean build requested - removing build\ ...'
    Remove-Item -Recurse -Force $buildDir
    Ok 'build\ removed'
}

$tools = Initialize-SonoraToolchain -BuildDir $buildDir -VcpkgRoot $VcpkgRoot -NoNinja:$NoNinja

# Configure only when the build isn't configured yet (or after -Clean). An existing cache is
# reused as-is; `cmake --build` re-runs configure automatically if CMakeLists changed.
if (-not (Test-Path (Join-Path $buildDir 'CMakeCache.txt'))) {
    Invoke-SonoraConfigure -BuildDir $buildDir -VcpkgToolchain $tools.Toolchain -UseNinja $tools.UseNinja
} else {
    Ok 'Already configured (reusing build\ - pass -Clean to reconfigure from scratch)'
}

# A running instance would lock Sonora.exe and fail the link (LNK1104) - close it first.
Stop-SonoraInstance

$targets = @('Sonora', 'SonoraResources')
if ($Full) { $targets += 'vst_render' }
Invoke-SonoraBuild -BuildDir $buildDir -Targets $targets

$exe = Find-SonoraExe -BuildDir $buildDir
Write-Host ''
Write-Host '=========================================='
if ($exe) {
    Ok "Build complete: $exe"
    Write-Host ''
    Write-Host 'Run it with:'
    Write-Host "  $exe"
    Write-Host '  (or: scripts\win\run.ps1  to build + launch)'
} else {
    Warn 'Build finished but Sonora.exe was not found where expected.'
}
Write-Host '=========================================='
