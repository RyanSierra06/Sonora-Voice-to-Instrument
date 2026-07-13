<#
Windows port of scripts/mac/setup_effects.sh. Fetches the hosted reverb VST3 that
backend/user_fx.py uses for the per-clip "Reverb" effect: Dragonfly Reverb 3.2.10
(GPL-3.0, free, Michael Willis). The win64 bundles come from our self-hosted
mirror (one codeload zip, unmodified official release; credits + GPL notes in the
mirror README):
  https://github.com/RyanSierra06/Sonora-Plugins
Copies windows\Dragonfly*.vst3 into resources\plugins\ (gitignored). Best-effort:
if anything is missing the effect still works via pedalboard's built-in reverb
(see user_fx._hosted_reverb).
#>
. (Join-Path $PSScriptRoot '_content_lib.ps1')

$pluginsDir = Join-Path $script:SonoraRoot 'resources\plugins'
New-Item -ItemType Directory -Force -Path $pluginsDir | Out-Null

function Have-Reverb { (Get-ChildItem -Path $pluginsDir -Filter 'Dragonfly*.vst3' -ErrorAction SilentlyContinue | Select-Object -First 1) }

if (Have-Reverb) { Sonora-Say "Dragonfly reverb already present in plugins\ - skipping."; exit 0 }

$work = Join-Path $env:TEMP ("sonora_dragonfly_" + [guid]::NewGuid().ToString('N').Substring(0,8))
Sonora-Say "Downloading Dragonfly Reverb 3.2.10 (plugin mirror, ~110 MB)..."
$root = Get-SonoraGitHubZip 'RyanSierra06/Sonora-Plugins' 'main' $work
if ($root) {
    $copied = 0
    Get-ChildItem -Path (Join-Path $root 'windows') -Filter 'Dragonfly*.vst3' -ErrorAction SilentlyContinue | ForEach-Object {
        $target = Join-Path $pluginsDir $_.Name
        if (Test-Path $target) { Remove-Item -Recurse -Force $target }
        Copy-Item -Recurse -Force $_.FullName $target
        $copied++
    }
    if ($copied -gt 0) { Sonora-Say "Installed Dragonfly reverb into plugins\ (gitignored)." }
    else { Sonora-Warn2 "no Dragonfly*.vst3 in mirror - Reverb uses pedalboard's built-in." }
} else {
    Sonora-Warn2 "download failed - user-facing Reverb falls back to pedalboard's built-in."
}

Remove-Item -Recurse -Force $work -ErrorAction SilentlyContinue
exit 0
