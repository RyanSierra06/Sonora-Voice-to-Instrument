<#
run.ps1 — Windows analogue of scripts/mac/run.sh.

Builds the Sonora GUI app (incremental by default), then launches it so you can verify the
UI/icon end to end. Finds/clones JUCE and ensures PortAudio (vcpkg) the same way build.ps1
does.

Usage (from a normal or Developer PowerShell, anywhere):
  scripts\win\run.ps1              # incremental build + launch
  scripts\win\run.ps1 clean        # full rebuild from scratch, then launch
  scripts\win\run.ps1 -Clean       # same as `clean`
  scripts\win\run.ps1 -Yes         # skip the "run now?" prompt (auto-launch)
  scripts\win\run.ps1 -Full        # also build vst_render (synth engine CLI)
  scripts\win\run.ps1 -VcpkgRoot C:\vcpkg
  scripts\win\run.ps1 -NoNinja     # force the Visual Studio generator

Launching the freshly built exe shows the home screen (and every DAW header), so the Sonora
document icon is immediately visible. Recording/synthesis needs the Python backend + engines
(provisioned by the installer) - not required just to verify the icon.
#>
[CmdletBinding()]
param(
    [Parameter(Position = 0)]
    [string]$Task,
    [switch]$Clean,
    [switch]$Full,
    [switch]$Yes,
    [switch]$NoNinja,
    [string]$VcpkgRoot
)

$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot '_build_common.ps1')

Write-Host '=========================================='
Write-Host '  SONORA - Voice to Instrument (Windows)'
Write-Host '=========================================='
Write-Host ''

$doClean  = $Clean.IsPresent -or ($Task -eq 'clean') -or ($Task -eq '--clean')
$buildDir = Join-Path $RepoRoot 'build'

if ($doClean) {
    if (Test-Path $buildDir) {
        Info 'Clean rebuild requested - wiping build\ ...'
        Remove-Item -Recurse -Force $buildDir
    }
    Ok 'Build directory cleaned'
} else {
    Info "Incremental build (run 'scripts\win\run.ps1 clean' to force a full rebuild)"
}
Write-Host ''

$tools = Initialize-SonoraToolchain -BuildDir $buildDir -VcpkgRoot $VcpkgRoot -NoNinja:$NoNinja

if (-not (Test-Path (Join-Path $buildDir 'CMakeCache.txt'))) {
    Invoke-SonoraConfigure -BuildDir $buildDir -VcpkgToolchain $tools.Toolchain -UseNinja $tools.UseNinja
} else {
    Ok 'CMake already configured (incremental) - skipping configure'
}

# Close any running instance BEFORE building: a live Sonora.exe is locked and can't be
# relinked (LNK1104). This also means the freshly built exe is the one we launch below.
Stop-SonoraInstance

$targets = @('Sonora', 'SonoraResources')
if ($Full) { $targets += 'vst_render' }
Invoke-SonoraBuild -BuildDir $buildDir -Targets $targets

$exe = Find-SonoraExe -BuildDir $buildDir
if (-not $exe) { Die 'Sonora.exe not found after build - check the build output above.' }

Write-Host ''
Write-Host '=========================================='
Ok "Build successful: $exe"
Write-Host '=========================================='
Write-Host ''

# Prompt before launching (mirror run.sh), unless -Yes.
if (-not $Yes) {
    $reply = Read-Host 'Run Sonora now? (Y/n)'
    if ($reply -match '^[Nn]') {
        Write-Host ''
        Write-Host 'To run later:'
        Write-Host "  $exe"
        Write-Host ''
        return
    }
}

# Safety net: close any instance that reappeared since the pre-build close, so the freshly
# built exe is the one that launches.
Stop-SonoraInstance

Info 'Launching Sonora...'
Start-Process -FilePath $exe
Ok 'Application launched.'
Write-Host ''
