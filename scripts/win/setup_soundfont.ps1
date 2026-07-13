<#
Windows port of scripts/mac/setup_soundfont.sh. Downloads the SoundFonts the FluidSynth
fallback path uses, into resources\soundfonts\ (gitignored). This is the CRITICAL
content pack: FluidR3_GM.sf2 is the General MIDI fallback voice for every instrument
without a dedicated SFZ, so without it synthesis is badly degraded.
  FluidR3_GM.sf2  General MIDI fallback (~140MB, MIT-style).
  trap_kit.sf2    Roland TR-808 drum kit (~0.4MB, MIT).
Both come from our self-hosted mirror: https://github.com/RyanSierra06/Sonora-Soundfonts
FluidR3_GM.sf2 is over GitHub's 100 MB file limit, so the mirror stores it in two
chunks that are downloaded, joined, and checksum-verified here.
#>
. (Join-Path $PSScriptRoot '_content_lib.ps1')

$sfDir = Join-Path $script:SonoraRoot 'resources\soundfonts'
New-Item -ItemType Directory -Force -Path $sfDir | Out-Null

$raw = 'https://raw.githubusercontent.com/RyanSierra06/Sonora-Soundfonts/main'

# --- FluidR3_GM.sf2 (two chunks -> join -> verify) ------------------------------
$fluidDest = Join-Path $sfDir 'FluidR3_GM.sf2'
if (Test-Path $fluidDest) {
    Sonora-Say "FluidR3_GM.sf2 already exists in soundfonts\ - skipping."
} else {
    $parts = @('aa', 'ab')
    $shaFile = Join-Path $sfDir 'FluidR3_GM.sf2.sha256'
    $ok = $true
    foreach ($p in $parts) {
        $dest = Join-Path $sfDir "FluidR3_GM.sf2.part-$p"
        if (-not (Get-SonoraDownload "$raw/FluidR3_GM/FluidR3_GM.sf2.part-$p" $dest "FluidR3_GM.sf2 part $p (~70-80MB)")) { $ok = $false }
    }
    if (-not (Get-SonoraDownload "$raw/FluidR3_GM/FluidR3_GM.sf2.sha256" $shaFile $null)) { $ok = $false }
    if ($ok) {
        $joined = "$fluidDest.partial"
        $out = [IO.File]::Create($joined)
        foreach ($p in $parts) {
            $bytes = [IO.File]::ReadAllBytes((Join-Path $sfDir "FluidR3_GM.sf2.part-$p"))
            $out.Write($bytes, 0, $bytes.Length)
        }
        $out.Close()
        $want = ((Get-Content $shaFile -Raw) -split '\s+')[0].Trim().ToLower()
        $got  = (Get-FileHash -Algorithm SHA256 $joined).Hash.ToLower()
        if ($want -and ($want -eq $got)) {
            Move-Item -Force $joined $fluidDest
            Sonora-Say "Saved soundfonts\FluidR3_GM.sf2 (checksum OK)"
        } else {
            Sonora-Warn2 "FluidR3_GM.sf2 checksum mismatch - discarding (re-run to retry)."
            Remove-Item -Force $joined -ErrorAction SilentlyContinue
        }
    } else {
        Sonora-Warn2 "failed to download FluidR3_GM.sf2 parts - GM fallback degraded."
    }
    foreach ($p in $parts) { Remove-Item -Force (Join-Path $sfDir "FluidR3_GM.sf2.part-$p") -ErrorAction SilentlyContinue }
    Remove-Item -Force $shaFile -ErrorAction SilentlyContinue
}

# --- trap_kit.sf2 ---------------------------------------------------------------
$trapDest = Join-Path $sfDir 'trap_kit.sf2'
if (Test-Path $trapDest) {
    Sonora-Say "trap_kit.sf2 already exists in soundfonts\ - skipping."
} else {
    if (Get-SonoraDownload "$raw/HS-TR-808-Drums.sf2" $trapDest 'trap_kit.sf2 (~0.4MB)') {
        Sonora-Say "Saved soundfonts\trap_kit.sf2"
    }
}

Sonora-Say "Done. SoundFonts are in soundfonts\."

# Success even if a download warned — the app degrades gracefully.
exit 0
