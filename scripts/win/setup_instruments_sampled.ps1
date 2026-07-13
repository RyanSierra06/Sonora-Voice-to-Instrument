<#
Windows port of scripts/mac/setup_instruments_sampled.sh. Installs the sample-based
instruments into resources\instruments\sampled\ (gitignored) from two self-hosted
mirrors (codeload zips, no git required; original authors credited in the mirror
READMEs + resources\soundfonts\CREDITS.md):
  https://github.com/RyanSierra06/Sonora-Instruments-Sampled
    Korg X5D rompler patches (pre-converted SFZ in converted\), the sfzinstruments
    SFZ-native libraries, Mellotron tape banks, and the Terkelsen marimba.
  https://github.com/RyanSierra06/Sonora-Instruments-Orchestra
    Virtual Playing Orchestra 3, VSCO2 CE brass, and VCSL (pre-converted SFZ).
The X5D/VCSL note-maps are stored pre-converted in the mirrors (under converted\), so this script
just copies folders — no Python or conversion tools needed. The Drawbar Organ is handled by
setup_instruments.ps1.
Every item is best-effort: a failure warns and is skipped (falls back to GM).
See scripts/mac/setup_instruments_sampled.sh for the authoritative source-of-truth list.
#>
. (Join-Path $PSScriptRoot '_content_lib.ps1')

$instDir = Join-Path $script:SonoraRoot 'resources\instruments\sampled'
$work    = Join-Path $env:TEMP ("sonora_sampled_" + [guid]::NewGuid().ToString('N').Substring(0,8))
New-Item -ItemType Directory -Force -Path $instDir | Out-Null
New-Item -ItemType Directory -Force -Path $work | Out-Null

# An instrument is present when its folder contains any .sfz.
function Has-Sfz($dir) {
    (Test-Path $dir) -and (Get-ChildItem -Path $dir -Recurse -Filter '*.sfz' -ErrorAction SilentlyContinue | Select-Object -First 1)
}

# Verbatim copy of a mirror folder into instruments\sampled\<name>.
function Install-Tree($src, $name) {
    $dest = Join-Path $instDir $name
    if (Has-Sfz $dest) { Sonora-Say "  $name already present - skipping."; return }
    if (-not (Test-Path $src)) { Sonora-Warn2 "$name missing from mirror - falls back to GM."; return }
    Copy-SonoraTree $src $dest
    Sonora-Say "  installed $name"
}

# --- Sonora-Instruments-Sampled -------------------------------------------------
# Korg X5D (90s rompler), pre-converted SFZ. Install key == registry/menu key.
$x5d = @(
    'Super EP', 'Digital Piano', 'Fat Piano', 'Stereo Keys'
    'Ice Bells', 'Java Bells', 'Lunar Bells'
    'Big Swell Pad', 'Layer Synth', 'New Worlds Pad'
    'Full Strings', 'String Machine', 'Choir Vox', 'Analog Bass'
    'Megatron', 'Moonstone'
)
# SFZ-native libraries, installed verbatim (folder name == install name).
# jlearman.jRhodes3d is stored pre-patched (prefix_sfz_path= -> default_path=).
$sfzNative = @(
    'SplendidGrandPiano', 'GregSullivan.E-Pianos', 'MTG.SoloSax', 'cowsynth'
    'OvationGuitar', 'jlearman.jRhodes3d', 'Harp', 'Terkelsen.Marimba'
)
# Mellotron tape banks: "<mirror folder>|<install name>"
$mellotron = @(
    'MkII Flute|Mellotron Flute'
    'MkII Violins|Mellotron Strings'
    'Combined Choir|Mellotron Choir'
)

$need = $false
foreach ($n in ($x5d + $sfzNative)) { if (-not (Has-Sfz (Join-Path $instDir $n))) { $need = $true } }
foreach ($pair in $mellotron) { if (-not (Has-Sfz (Join-Path $instDir ($pair -split '\|', 2)[1]))) { $need = $true } }

if ($need) {
    Sonora-Say "Downloading sampled instruments (one archive, ~690 MB)..."
    $root = Get-SonoraGitHubZip 'RyanSierra06/Sonora-Instruments-Sampled' 'main' $work
    if ($root) {
        foreach ($n in $x5d) { Install-Tree (Join-Path $root "converted\$n") $n }
        foreach ($n in $sfzNative) { Install-Tree (Join-Path $root $n) $n }
        foreach ($pair in $mellotron) {
            $parts = $pair -split '\|', 2
            $src = Join-Path $root ("Mellotron-SFZ\Mellotron\" + $parts[0]); $name = $parts[1]
            Install-Tree $src $name
            # Standardise the SFZ name to the install name (as the menu expects).
            $srcSfz = Join-Path (Join-Path $instDir $name) ($parts[0] + '.sfz')
            if (Test-Path $srcSfz) { Move-Item -Force $srcSfz (Join-Path (Join-Path $instDir $name) "$name.sfz") }
        }
    } else {
        Sonora-Warn2 "sampled mirror fetch failed - those instruments fall back to GM."
    }
} else {
    Sonora-Say "Sampled instruments already present - skipping."
}

# --- Sonora-Instruments-Orchestra -------------------------------------------------
# VCSL idiophones/electrophones, pre-converted SFZ (VCSL labels middle C as C3).
$vcsl = @('Vibraphone', 'DX Piano', 'Clavinet', 'Glockenspiel', 'Tubular Bells', 'Kalimba', 'Balafon')

$need = $false
foreach ($n in (@('VPO', 'VSCO2') + $vcsl)) { if (-not (Has-Sfz (Join-Path $instDir $n))) { $need = $true } }

if ($need) {
    Sonora-Say "Downloading orchestral instruments (one archive, ~1.3 GB)..."
    $root = Get-SonoraGitHubZip 'RyanSierra06/Sonora-Instruments-Orchestra' 'main' $work
    if ($root) {
        Install-Tree (Join-Path $root 'VPO') 'VPO'       # real orchestra: strings/woodwinds/brass
        Install-Tree (Join-Path $root 'VSCO2') 'VSCO2'   # VSCO2 CE brass sustains
        foreach ($n in $vcsl) { Install-Tree (Join-Path $root "converted\$n") $n }
    } else {
        Sonora-Warn2 "orchestra mirror fetch failed - those instruments fall back to GM."
    }
} else {
    Sonora-Say "Orchestral instruments already present - skipping."
}

if (Test-Path $work) { Remove-Item -Recurse -Force $work -ErrorAction SilentlyContinue }
Sonora-Say "Done. Sampled instruments processed."
exit 0
