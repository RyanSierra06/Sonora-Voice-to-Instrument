#!/bin/bash
# Fetch the hosted high-quality reverb plugin that backend/pipeline/effects/user_fx.py uses for the
# user-facing per-clip "Reverb" effect. Same delivery pattern as setup_plugins.sh:
# plugins/ is gitignored, this downloads into it, and if anything is missing the
# effects still work via pedalboard's built-in reverb (see user_fx_builders._hosted_reverb).
#
# v1 plugin: **Dragonfly Reverb** (GPL-3.0, free, VST3, Michael Willis) — excellent
# hall/room/plate algorithmic reverb. The bundles come from our self-hosted mirror,
# which stores the unmodified official 3.2.10 release for macOS and Windows
# (credits + GPL notes in the mirror README):
#   https://github.com/RyanSierra06/Sonora-Plugins
# Everything here is best-effort: a failed download just means the built-in
# reverb is used.

set -u  # (intentionally NOT `set -e`: this whole stage is optional)

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
PLUGINS_DIR="$ROOT/resources/plugins"
mkdir -p "$PLUGINS_DIR"

TARBALL="https://codeload.github.com/RyanSierra06/Sonora-Plugins/tar.gz/refs/heads/main"

have_reverb() { ls "$PLUGINS_DIR"/Dragonfly*.vst3 >/dev/null 2>&1; }

if have_reverb; then
    echo "Dragonfly reverb already present in plugins/ — skipping."
    exit 0
fi

if [ "$(uname)" != "Darwin" ]; then
    echo "Non-macOS: drop a reverb *.vst3 into plugins/ manually; built-in reverb used otherwise."
    exit 0
fi

WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT
echo "Downloading Dragonfly Reverb 3.2.10 (plugin mirror, ~110 MB)…"
copied=0
if curl -fL --retry 2 --max-time 600 "$TARBALL" | tar -xz -C "$WORK"; then
    for vst3 in "$WORK/Sonora-Plugins-main/macos/"Dragonfly*.vst3; do
        [ -d "$vst3" ] || continue
        cp -R "$vst3" "$PLUGINS_DIR/" && copied=1
    done
else
    echo "WARNING: download failed — user-facing Reverb falls back to pedalboard's built-in."
fi

# Clear macOS Gatekeeper quarantine so the unsigned VST3 can load headlessly.
xattr -dr com.apple.quarantine "$PLUGINS_DIR" 2>/dev/null || true

if have_reverb; then
    echo "Installed Dragonfly reverb into plugins/ (gitignored)."
    echo "user_fx_builders.py will host it for the 'Reverb' effect; built-in reverb is the fallback."
else
    echo "Could not fetch Dragonfly from the mirror — user-facing Reverb uses pedalboard's"
    echo "built-in reverb instead. To host a plugin, drop any reverb *.vst3 into plugins/."
fi
