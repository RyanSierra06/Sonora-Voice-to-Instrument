<#
Windows port of scripts/mac/setup_instruments_hq.sh. The marquee SFZ multisamples: a
real 1977 Rhodes Mk I and the Salamander Yamaha grand, into resources\instruments\.
Both come from our self-hosted mirror (one codeload zip, no git required):
  https://github.com/RyanSierra06/Sonora-Instruments-HQ
Failures fall back to FluidR3 GM (still audible, lower fi).
Licenses: jRhodes3c - free for any use (Jeff Learman). Salamander Grand V3 - CC-BY 3.0
(Alexander Holm), REQUIRES attribution. See the mirror README + soundfonts/CREDITS.md.
#>
. (Join-Path $PSScriptRoot '_content_lib.ps1')

$instDir = Join-Path $script:SonoraRoot 'resources\instruments'
New-Item -ItemType Directory -Force -Path $instDir | Out-Null
$work = Join-Path $env:TEMP ("sonora_hq_" + [guid]::NewGuid().ToString('N').Substring(0,8))

function Have-Instrument($name) {
    $dest = Join-Path $instDir $name
    (Test-Path $dest) -and (Get-ChildItem $dest -ErrorAction SilentlyContinue)
}

if ((Have-Instrument 'jrhodes') -and (Have-Instrument 'salamander')) {
    Sonora-Say "HQ instruments already present - skipping."
    exit 0
}

Sonora-Say "Downloading HQ instruments (one archive, ~730 MB)..."
$root = Get-SonoraGitHubZip 'RyanSierra06/Sonora-Instruments-HQ' 'main' $work
if ($root) {
    # jrhodes/    real 1977 Rhodes Mark I Stage 73 (looped FLAC multisample)
    # salamander/ Salamander Grand Piano V3 (Yamaha C5, 48k/24-bit FLAC)
    foreach ($name in 'jrhodes', 'salamander') {
        if (Have-Instrument $name) { Sonora-Say "$name already present - skipping."; continue }
        $src = Join-Path $root $name
        if (Test-Path $src) {
            Copy-SonoraTree $src (Join-Path $instDir $name)
            Sonora-Say "  installed $name"
        } else {
            Sonora-Warn2 "$name missing from mirror - falls back to FluidR3 GM."
        }
    }
} else {
    Sonora-Warn2 "failed to fetch the HQ mirror - those instruments fall back to FluidR3 GM."
}

if (Test-Path $work) { Remove-Item -Recurse -Force $work -ErrorAction SilentlyContinue }
Sonora-Say "Done. New instruments are in instruments\."
exit 0
