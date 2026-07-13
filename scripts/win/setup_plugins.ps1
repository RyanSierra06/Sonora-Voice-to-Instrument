<#
Windows port of scripts/mac/setup_plugins.sh. Fetches the real VST3 synth the "vst"
engine renders through (bin\vst_render.exe): Surge XT 1.3.4 (GPL-3.0, free, Surge
Synth Team). The win64 bundle comes from our self-hosted mirror (one codeload zip,
unmodified official release; credits + GPL notes in the mirror README):
  https://github.com/RyanSierra06/Sonora-Plugins
Extracts windows\Surge XT.vst3 into resources\plugins\ (gitignored). If it fails,
the Surge Synth (VST) instrument falls back to an SFZ.
#>
. (Join-Path $PSScriptRoot '_content_lib.ps1')

$pluginsDir = Join-Path $script:SonoraRoot 'resources\plugins'
New-Item -ItemType Directory -Force -Path $pluginsDir | Out-Null

$surgeDest = Join-Path $pluginsDir 'Surge XT.vst3'

if (Test-Path $surgeDest) {
    Sonora-Say "Surge XT.vst3 already present - skipping."
} else {
    $work = Join-Path $env:TEMP ("sonora_surge_" + [guid]::NewGuid().ToString('N').Substring(0,8))
    Sonora-Say "Downloading Surge XT 1.3.4 (plugin mirror, ~110 MB)..."
    $root = Get-SonoraGitHubZip 'RyanSierra06/Sonora-Plugins' 'main' $work
    if ($root) {
        $src = Join-Path $root 'windows\Surge XT.vst3'
        if (Test-Path $src) {
            if (Test-Path $surgeDest) { Remove-Item -Recurse -Force $surgeDest }
            Copy-Item -Recurse -Force $src $surgeDest
            Sonora-Say "Installed plugins\Surge XT.vst3"
        } else {
            Sonora-Warn2 "Surge XT.vst3 not found in mirror - Surge Synth (VST) falls back to SFZ."
        }
    } else {
        Sonora-Warn2 "Surge XT download failed - Surge Synth (VST) falls back to SFZ."
    }
    Remove-Item -Recurse -Force $work -ErrorAction SilentlyContinue
}

Sonora-Say "Done. Real VST(s) in plugins\ (gitignored)."
exit 0
