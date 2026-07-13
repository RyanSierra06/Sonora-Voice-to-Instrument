#!/bin/bash
# Downloads the free/CC SFZ instrument libraries Sonora renders modern-genre
# sounds through, into instruments/freepats/<name>/. instruments/ is gitignored —
# this script is the delivery mechanism (same pattern as setup_soundfont.sh).
#
# All content comes from our self-hosted mirror so installs never depend on
# third-party repo availability. One shallow clone delivers every instrument,
# including the Drawbar Organ, which installs into freepats/ like the rest.
#
# Everything is FreePats content under Creative Commons Zero (CC0 / public
# domain) — free to use and redistribute, including commercially. Original
# sources are credited in the mirror README and soundfonts/CREDITS.md.
# Mirror: https://github.com/RyanSierra06/Sonora-Instruments-Freepats
set -e

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
INST_DIR="$ROOT/resources/instruments/freepats"
mkdir -p "$INST_DIR"

# codeload tarball rather than git clone: fresh Macs have no git (invoking it
# pops the Xcode CLT dialog); curl + tar ship with macOS.
TARBALL="https://codeload.github.com/RyanSierra06/Sonora-Instruments-Freepats/tar.gz/refs/heads/main"

# Folder names inside the mirror == install names under instruments/freepats/.
INSTRUMENTS=(
    # Keys / electric pianos (R&B, trap, lo-fi)
    fm-piano1         # FM Piano 1  -> Rhodes EP / Trap Keys
    fm-piano2         # FM Piano 2  -> Wurli EP / Electric Piano
    old-piano-FB      # Old Piano   -> Warm Keys / Lo-Fi Keys
    # Bass
    lately-bass       # Lately Bass -> Smooth Bass
    synth-bass-1      # Synth Bass 1 -> 808 Bass
    synth-bass-2      # Synth Bass 2 -> Sub Bass
    electric-bass-YR  # Electric Bass -> House Bass
    # Pads
    synth-pad-bowed   # Bowed Pad   -> Soft Pad
    sweep-pad         # Sweep Pad   -> Big Pad
    new-age           # New Age     -> Dreamy Keys
    # Leads / plucks / bells
    synth-bass-lead   # Synth Bass & Lead -> Supersaw Lead
    synth-fifths      # Synth Fifths -> Analog Lead
    synth-square      # Synth Square -> Dark Pluck
    synth-crystal     # Synth Crystal -> EDM Pluck
    tubular-bells1    # Tubular Bells -> Bells
    synth-soundtrack  # Synth Soundtrack -> Vintage Synth
    # Guitar (alt / psych rock)
    e-guitar-FSBS-clean  # Electric Guitar (clean) -> Electric Guitar
    # Hammond
    DrawbarOrgan      # Drawbar Organ Emulation -> Soul Organ
)

have() { [ -d "$INST_DIR/$1" ] && [ -n "$(ls -A "$INST_DIR/$1" 2>/dev/null)" ]; }

missing=0
for name in "${INSTRUMENTS[@]}"; do have "$name" || missing=1; done
if [ "$missing" -eq 0 ]; then
    echo "All FreePats instruments already present — skipping."
    exit 0
fi

WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT
echo "Downloading FreePats instruments (one archive, ~280 MB)..."
if ! curl -fL --retry 2 --max-time 1800 "$TARBALL" | tar -xz -C "$WORK"; then
    echo "WARNING: failed to fetch the FreePats mirror — those instruments fall back to FluidR3."
    exit 0
fi
mv "$WORK/Sonora-Instruments-Freepats-main" "$WORK/mirror"

for name in "${INSTRUMENTS[@]}"; do
    if have "$name"; then
        echo "$name already present — skipping."
        continue
    fi
    if [ ! -d "$WORK/mirror/$name" ]; then
        echo "WARNING: $name missing from mirror — that instrument will fall back to FluidR3."
        continue
    fi
    rm -rf "$INST_DIR/$name"
    mkdir -p "$INST_DIR/$name"
    cp -R "$WORK/mirror/$name/." "$INST_DIR/$name/"
    echo "installed $name"
done

echo "Done. Instruments are in instruments/freepats/."
