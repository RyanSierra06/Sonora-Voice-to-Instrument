#!/bin/bash
# Fetch the real VST3 instrument plugin the "vst" engine renders through
# (bin/vst_render): **Surge XT** (GPL-3.0, free, Surge Synth Team) — a real
# producer synth, proven to render headlessly through bin/vst_render with its
# default patch ("Surge Synth (VST)" in the menu). plugins/ is gitignored, this
# script downloads into it, and anything missing falls back to a high-quality SFZ
# at render time (the app still sounds — see
# backend/pipeline/instruments/resolvers.py::resolve_engine).
#
# The bundle comes from our self-hosted mirror, which stores the unmodified
# official 1.3.4 release for macOS and Windows (credits + GPL notes in the
# mirror README): https://github.com/RyanSierra06/Sonora-Plugins
#
# NOTE on curated patches: Surge restores a *specific* patch via its editor/message
# thread, which an offline renderer can't drive — so the catalog's curated sounds
# are high-quality SFZ multisamples (setup_instruments*.sh), not per-patch VST
# presets. Surge here is the real-VST synth slot using its default patch.

set -u  # (intentionally NOT `set -e`: this whole stage is optional)

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
PLUGINS_DIR="$ROOT/resources/plugins"
mkdir -p "$PLUGINS_DIR"

TARBALL="https://codeload.github.com/RyanSierra06/Sonora-Plugins/tar.gz/refs/heads/main"

if [ -d "$PLUGINS_DIR/Surge XT.vst3" ]; then
    echo "Surge XT.vst3 already present — skipping."
else
    WORK="$(mktemp -d)"
    trap 'rm -rf "$WORK"' EXIT
    echo "Downloading Surge XT 1.3.4 (plugin mirror, ~110 MB)…"
    if curl -fL --retry 2 --max-time 600 "$TARBALL" | tar -xz -C "$WORK"; then
        src="$WORK/Sonora-Plugins-main/macos/Surge XT.vst3"
        if [ -d "$src" ]; then
            cp -R "$src" "$PLUGINS_DIR/"
            echo "Installed plugins/Surge XT.vst3"
        else
            echo "WARNING: Surge XT.vst3 not in mirror archive — Surge Synth (VST) falls back to SFZ."
        fi
    else
        echo "WARNING: Surge XT download failed — Surge Synth (VST) falls back to SFZ."
    fi
fi

# Surge's factory data (wavetables/skins) lives in Application Support. It is NOT
# required for the default patch we render. (Left manual on purpose.)

# Clear macOS Gatekeeper quarantine so the downloaded, unsigned VST3 can load.
if [ "$(uname)" = "Darwin" ]; then
    xattr -dr com.apple.quarantine "$PLUGINS_DIR" 2>/dev/null || true
fi

echo ""
echo "Done. Real VST(s) in plugins/ (gitignored)."
echo "Verify:  bin/vst_render --vst \"plugins/Surge XT.vst3\" --midi test.mid --wav /tmp/s.wav -s 44100"
echo "Then \"Surge Synth (VST)\" in the instrument menu renders through the real plugin."
