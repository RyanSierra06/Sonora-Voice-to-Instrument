#!/bin/bash
# High-quality SFZ libraries beyond the FreePats set (setup_instruments.sh).
# These are the marquee multisamples — a real 1977 Rhodes Mk I and a real Yamaha
# grand — that the curated instrument list points at. Same delivery pattern as
# setup_instruments.sh: instruments/ is gitignored, this script downloads into it,
# and anything that fails to download falls back to FluidR3 GM at render time
# (the app still makes a sound), just lower fidelity.
#
# Both come from our self-hosted mirror (one shallow clone):
#   https://github.com/RyanSierra06/Sonora-Instruments-HQ
# Licenses (credited in the mirror README + soundfonts/CREDITS.md):
#   jrhodes/    jRhodes3c — free for any use (Jeff Learman). Attribution appreciated.
#   salamander/ Salamander Grand V3 — CC-BY 3.0 (Alexander Holm). REQUIRES attribution.
set -e

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
INST_DIR="$ROOT/resources/instruments"
mkdir -p "$INST_DIR"

# codeload tarball rather than git clone: fresh Macs have no git (invoking it
# pops the Xcode CLT dialog); curl + tar ship with macOS.
TARBALL="https://codeload.github.com/RyanSierra06/Sonora-Instruments-HQ/tar.gz/refs/heads/main"

have() { [ -d "$INST_DIR/$1" ] && [ -n "$(ls -A "$INST_DIR/$1" 2>/dev/null)" ]; }

if have jrhodes && have salamander; then
    echo "HQ instruments already present — skipping."
    exit 0
fi

WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT
echo "Downloading HQ instruments (one archive, ~730 MB)..."
if ! curl -fL --retry 2 --max-time 1800 "$TARBALL" | tar -xz -C "$WORK"; then
    echo "WARNING: failed to fetch the HQ mirror — those instruments fall back to FluidR3 GM."
    exit 0
fi
mv "$WORK/Sonora-Instruments-HQ-main" "$WORK/mirror"

# Real 1977 Rhodes Mark I Stage 73 (looped FLAC multisample) -> Rhodes Mk I / Suitcase / Neo-Soul EP
# Salamander Grand Piano V3 (Yamaha C5, 48k/24-bit FLAC) -> Steinway/Yamaha/Upright/Felt/Tape Piano
for name in jrhodes salamander; do
    if have "$name"; then
        echo "$name already present — skipping."
        continue
    fi
    if [ ! -d "$WORK/mirror/$name" ]; then
        echo "WARNING: $name missing from mirror — falls back to FluidR3 GM."
        continue
    fi
    rm -rf "$INST_DIR/$name"
    mkdir -p "$INST_DIR/$name"
    cp -R "$WORK/mirror/$name/." "$INST_DIR/$name/"
    echo "installed $name"
done

echo ""
echo "Done. New instruments are in instruments/."
