<#
Windows port of scripts/mac/setup_instruments.sh. Downloads the free/CC0 FreePats SFZ
instrument libraries into resources\instruments\freepats\<name>\ (gitignored) from
our self-hosted mirror (one codeload zip, no git required):
  https://github.com/RyanSierra06/Sonora-Instruments-Freepats
Includes the Drawbar Organ. Anything that fails to download falls back to
FluidR3 GM at render time (the app still sounds). All CC0 (public domain);
original sources credited in the mirror README.
#>
. (Join-Path $PSScriptRoot '_content_lib.ps1')

$instDir = Join-Path $script:SonoraRoot 'resources\instruments\freepats'
New-Item -ItemType Directory -Force -Path $instDir | Out-Null
$work = Join-Path $env:TEMP ("sonora_freepats_" + [guid]::NewGuid().ToString('N').Substring(0,8))

# Folder names inside the mirror == install names under instruments\freepats\.
$instruments = @(
    'fm-piano1', 'fm-piano2', 'old-piano-FB'                                      # keys / EPs
    'lately-bass', 'synth-bass-1', 'synth-bass-2', 'electric-bass-YR'             # bass
    'synth-pad-bowed', 'sweep-pad', 'new-age'                                     # pads
    'synth-bass-lead', 'synth-fifths', 'synth-square', 'synth-crystal'            # leads / plucks
    'tubular-bells1', 'synth-soundtrack'                                          # bells / vintage
    'e-guitar-FSBS-clean'                                                         # guitar
    'DrawbarOrgan'                                                                # Hammond (Soul Organ)
)

function Have-Instrument($name) {
    $dest = Join-Path $instDir $name
    (Test-Path $dest) -and (Get-ChildItem $dest -ErrorAction SilentlyContinue)
}

$missing = @($instruments | Where-Object { -not (Have-Instrument $_) })
if (-not $missing) {
    Sonora-Say "All FreePats instruments already present - skipping."
    exit 0
}

Sonora-Say "Downloading FreePats instruments (one archive, ~280 MB)..."
$root = Get-SonoraGitHubZip 'RyanSierra06/Sonora-Instruments-Freepats' 'main' $work
if ($root) {
    foreach ($name in $instruments) {
        if (Have-Instrument $name) { Sonora-Say "$name already present - skipping."; continue }
        $src = Join-Path $root $name
        if (Test-Path $src) {
            Copy-SonoraTree $src (Join-Path $instDir $name)
            Sonora-Say "  installed $name"
        } else {
            Sonora-Warn2 "$name missing from mirror - falls back to FluidR3."
        }
    }
} else {
    Sonora-Warn2 "failed to fetch the FreePats mirror - those instruments fall back to FluidR3."
}

if (Test-Path $work) { Remove-Item -Recurse -Force $work -ErrorAction SilentlyContinue }
Sonora-Say "Done. Instruments are in instruments\freepats\."
exit 0
