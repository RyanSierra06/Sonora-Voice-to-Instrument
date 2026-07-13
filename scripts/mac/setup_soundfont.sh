#!/bin/bash
# Downloads the SoundFonts used by the FluidSynth fallback path, into soundfonts/.
# soundfonts/*.sf2 is gitignored — this script is the delivery mechanism.
#
#   FluidR3_GM.sf2   General MIDI fallback for any instrument without an SFZ.
#   trap_kit.sf2     Authentic Roland TR-808 drum kit (GM channel-10 layout) —
#                    used by the drum:* instruments.
#
# Both come from our self-hosted mirror:
#   https://github.com/RyanSierra06/Sonora-Soundfonts
# FluidR3_GM.sf2 is 142 MB — over GitHub's 100 MB file limit — so the mirror
# stores it in two chunks that we download, join, and checksum-verify here.
#
# The high-quality MELODIC instruments are SFZ (see setup_instruments.sh), not
# SoundFonts. Licenses (credited in the mirror README + CREDITS.md):
# FluidR3_GM — MIT-style (Frank Wen). trap_kit (HS TR-808 Drums by Thomas Hammer
# & Jeremy Arsenault) — MIT.
set -e

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
SF_DIR="$ROOT/resources/soundfonts"
mkdir -p "$SF_DIR"

RAW="https://raw.githubusercontent.com/RyanSierra06/Sonora-Soundfonts/main"

# fetch <filename> <url> <human-size>
fetch() {
    local name="$1" url="$2" size="$3"
    if [ -f "$SF_DIR/$name" ]; then
        echo "$name already exists in soundfonts/ — skipping."
        return 0
    fi
    echo "Downloading $name ($size)..."
    if ! curl -fL -o "$SF_DIR/$name.partial" "$url"; then
        echo "WARNING: failed to download $name from $url"
        rm -f "$SF_DIR/$name.partial"
        return 0
    fi
    mv "$SF_DIR/$name.partial" "$SF_DIR/$name"
    echo "Saved soundfonts/$name"
}

# --- FluidR3_GM.sf2 (two chunks -> join -> verify) ------------------------------
if [ -f "$SF_DIR/FluidR3_GM.sf2" ]; then
    echo "FluidR3_GM.sf2 already exists in soundfonts/ — skipping."
else
    echo "Downloading FluidR3_GM.sf2 (~140MB, 2 parts)..."
    ok=1
    for part in aa ab; do
        curl -fL -o "$SF_DIR/FluidR3_GM.sf2.part-$part" \
            "$RAW/FluidR3_GM/FluidR3_GM.sf2.part-$part" || ok=0
    done
    curl -fsL -o "$SF_DIR/FluidR3_GM.sf2.sha256" "$RAW/FluidR3_GM/FluidR3_GM.sf2.sha256" || ok=0
    if [ "$ok" -eq 1 ]; then
        cat "$SF_DIR/FluidR3_GM.sf2.part-aa" "$SF_DIR/FluidR3_GM.sf2.part-ab" \
            > "$SF_DIR/FluidR3_GM.sf2.partial"
        want="$(awk '{print $1}' "$SF_DIR/FluidR3_GM.sf2.sha256")"
        got="$(shasum -a 256 "$SF_DIR/FluidR3_GM.sf2.partial" | awk '{print $1}')"
        if [ -n "$want" ] && [ "$want" = "$got" ]; then
            mv "$SF_DIR/FluidR3_GM.sf2.partial" "$SF_DIR/FluidR3_GM.sf2"
            echo "Saved soundfonts/FluidR3_GM.sf2 (checksum OK)"
        else
            echo "WARNING: FluidR3_GM.sf2 checksum mismatch — discarding (re-run to retry)."
            rm -f "$SF_DIR/FluidR3_GM.sf2.partial"
        fi
    else
        echo "WARNING: failed to download FluidR3_GM.sf2 parts — GM fallback degraded."
    fi
    rm -f "$SF_DIR"/FluidR3_GM.sf2.part-* "$SF_DIR/FluidR3_GM.sf2.sha256"
fi

fetch "trap_kit.sf2" "$RAW/HS-TR-808-Drums.sf2" "~0.4MB"

echo "Done. SoundFonts are in soundfonts/."
