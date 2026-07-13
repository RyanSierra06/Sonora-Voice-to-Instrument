<#
Windows port of scripts/mac/setup_engine.sh. Builds the sfizz_render CLI (the SFZ
multisample render engine) into src\backend\bin\sfizz_render.exe.

Requires git, cmake, and MSVC (Visual Studio Build Tools). This is normally run in
CI, which bundles the resulting sfizz_render.exe into the installer so end users
never build it. If the build is skipped/fails, the app falls back to the FluidSynth
SoundFont path. sfizz is LGPL/BSD; we invoke its standalone render CLI as a subprocess.
#>
$ErrorActionPreference = 'Stop'

$root   = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
$binDir = Join-Path $root 'src\backend\bin'
$work   = Join-Path $root 'src\backend\build_engine'
New-Item -ItemType Directory -Force -Path $binDir | Out-Null

$outBin = Join-Path $binDir 'sfizz_render.exe'
if (Test-Path $outBin) { Write-Host "sfizz_render.exe already built in bin\ - skipping."; exit 0 }

foreach ($tool in 'git', 'cmake') {
    if (-not (Get-Command $tool -ErrorAction SilentlyContinue)) {
        Write-Host "ERROR: '$tool' is required to build sfizz_render." -ForegroundColor Yellow
        exit 1
    }
}

New-Item -ItemType Directory -Force -Path $work | Out-Null
# sfizz source comes from our self-hosted snapshot (submodules already vendored,
# so no --recursive): https://github.com/RyanSierra06/Sonora-BuildTools (sfizz\).
# Sparse checkout skips the Windows CI payloads also stored in that repo.
$mirror = Join-Path $work 'mirror'
$src = Join-Path $mirror 'sfizz'
if (-not (Test-Path (Join-Path $src 'CMakeLists.txt'))) {
    Write-Host "Fetching sfizz source (self-hosted snapshot)..."
    if (Test-Path $mirror) { Remove-Item -Recurse -Force $mirror }
    # -c core.longpaths=true: sfizz vendors deeply-nested test files (doctest examples)
    # whose paths exceed Windows' 260-char MAX_PATH, so checkout fails without this.
    git -c core.longpaths=true clone --depth 1 --filter=blob:none --sparse https://github.com/RyanSierra06/Sonora-BuildTools.git $mirror
    if ($LASTEXITCODE -eq 0) { git -C $mirror sparse-checkout set sfizz }
    if ($LASTEXITCODE -ne 0 -or -not (Test-Path (Join-Path $src 'CMakeLists.txt'))) {
        if (Test-Path $mirror) { Remove-Item -Recurse -Force $mirror }
        git -c core.longpaths=true clone --depth 1 https://github.com/RyanSierra06/Sonora-BuildTools.git $mirror
        if ($LASTEXITCODE -ne 0) { Write-Host "ERROR: sfizz mirror clone failed." -ForegroundColor Yellow; exit 1 }
    }
}

$build = Join-Path $src 'build'
# Match the app build's runner workarounds: pin a stable MSVC toolset (< 14.50) and
# a Windows SDK below 26100 (the 26100 headers miscompile some builds). Both no-op
# on machines that only have one toolset/SDK.
$tools = Get-ChildItem `
    "C:\Program Files\Microsoft Visual Studio\*\*\VC\Tools\MSVC\*",`
    "C:\Program Files (x86)\Microsoft Visual Studio\*\*\VC\Tools\MSVC\*" `
    -Directory -ErrorAction SilentlyContinue |
    Where-Object { $_.Name -match '^\d+\.\d+\.\d+' }
# Only pin a toolset when a problematic one (>= 14.50) is actually installed to avoid;
# pinning otherwise passes a `-T version=` that CMake rejects on a single-toolset machine.
$needsPin = [bool]($tools | Where-Object { [version]$_.Name -ge [version]'14.50' })
$stable = if ($needsPin) {
    $tools | Where-Object { [version]$_.Name -lt [version]'14.50' } |
             Sort-Object { [version]$_.Name } | Select-Object -Last 1
} else { $null }
$inc = "C:\Program Files (x86)\Windows Kits\10\Include"
$sdks = Get-ChildItem $inc -Recurse -Filter windows.h -ErrorAction SilentlyContinue |
    Where-Object { $_.FullName -match '\\Include\\(10\.0\.\d+\.\d+)\\um\\windows\.h$' } |
    ForEach-Object { if ($_.FullName -match '\\Include\\(10\.0\.\d+\.\d+)\\um\\windows\.h$') { $matches[1] } }
$sysver = $sdks | Where-Object { [version]$_ -lt [version]'10.0.26100.0' } |
          Sort-Object { [version]$_ } | Select-Object -Last 1
$cfg = @('-S', $src, '-B', $build, '-A', 'x64')
if ($stable) { $cfg += @('-T', "version=$($stable.Name)") }
if ($sysver) { $cfg += "-DCMAKE_SYSTEM_VERSION=$sysver" }
$cfg += @('-DSFIZZ_RENDER=ON','-DSFIZZ_JACK=OFF','-DSFIZZ_VST=OFF','-DSFIZZ_LV2=OFF','-DSFIZZ_AU=OFF',
    '-DSFIZZ_SHARED=OFF','-DSFIZZ_DEMOS=OFF','-DSFIZZ_DEVTOOLS=OFF')
Write-Host "Configuring sfizz_render (MSVC x64, toolset=$($stable.Name), SDK=$sysver)..."
cmake @cfg
if ($LASTEXITCODE -ne 0) { Write-Host "ERROR: sfizz configure failed." -ForegroundColor Yellow; exit 1 }

Write-Host "Building sfizz_render (a few minutes)..."
cmake --build $build --config Release --target sfizz_render
if ($LASTEXITCODE -ne 0) { Write-Host "ERROR: sfizz build failed." -ForegroundColor Yellow; exit 1 }

$built = Get-ChildItem -Path $build -Recurse -Filter 'sfizz_render.exe' -ErrorAction SilentlyContinue | Select-Object -First 1
if (-not $built) { Write-Host "ERROR: sfizz_render.exe not produced." -ForegroundColor Yellow; exit 1 }
Copy-Item -Force $built.FullName $outBin
Write-Host "Done. sfizz_render.exe installed at bin\sfizz_render.exe"
exit 0
