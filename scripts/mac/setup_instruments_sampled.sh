#!/bin/bash
# Installs the sample-based instruments into instruments/sampled/. Same delivery
# pattern as setup_instruments_hq.sh: instruments/ is gitignored, anything that
# fails to download warns and is skipped (the registry entry then falls back to
# GM, so the app still sounds).
#
# All content comes from two self-hosted mirrors (original authors credited in
# the mirror READMEs + soundfonts/CREDITS.md):
#   https://github.com/RyanSierra06/Sonora-Instruments-Sampled
#     Korg X5D rompler patches (pre-converted SFZ in converted/), the
#     sfzinstruments SFZ-native libraries, Mellotron tape banks, and the
#     Terkelsen marimba.
#   https://github.com/RyanSierra06/Sonora-Instruments-Orchestra
#     Virtual Playing Orchestra 3, VSCO2 CE brass, and VCSL (pre-converted SFZ
#     in converted/).
#
# NOTE on the pre-converted folders: the SFZ note-maps for Decent Sampler .dslibrary files and raw
# VCSL WAVs are stored pre-converted in the mirrors (under converted/) and this script copies them
# verbatim — no Python or conversion tools needed. The raw sources are archived in the mirrors for
# provenance. The Drawbar Organ is handled by setup_instruments.sh (FreePats mirror -> freepats/).
set -e

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
INST_DIR="$ROOT/resources/instruments/sampled"
WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT
mkdir -p "$INST_DIR"

# codeload tarballs rather than git clones: fresh Macs have no git (invoking it
# pops the Xcode CLT dialog); curl + tar ship with macOS.
SAMPLED="https://codeload.github.com/RyanSierra06/Sonora-Instruments-Sampled/tar.gz/refs/heads/main"
ORCHESTRA="https://codeload.github.com/RyanSierra06/Sonora-Instruments-Orchestra/tar.gz/refs/heads/main"

# has_sfz <dir> — an instrument is present when its folder contains any .sfz.
has_sfz() { [ -d "$1" ] && find "$1" -name '*.sfz' -print -quit 2>/dev/null | grep -q .; }

# install_tree <src> <install name> — verbatim copy into instruments/sampled/.
install_tree() {
    local src="$1" name="$2" dest="$INST_DIR/$2"
    if has_sfz "$dest"; then echo "  $name already present — skipping."; return 0; fi
    if [ ! -d "$src" ]; then
        echo "  WARNING: $name missing from mirror — falls back to GM."
        return 0
    fi
    rm -rf "$dest"
    mkdir -p "$dest"
    cp -R "$src/." "$dest/"
    echo "  installed $name"
}

# --- Sonora-Instruments-Sampled -------------------------------------------------
# Korg X5D (90s rompler), pre-converted SFZ. Install key == registry/menu key.
X5D=("Super EP" "Digital Piano" "Fat Piano" "Stereo Keys" "Ice Bells" "Java Bells"
     "Lunar Bells" "Big Swell Pad" "Layer Synth" "New Worlds Pad" "Full Strings"
     "String Machine" "Choir Vox" "Analog Bass" "Megatron" "Moonstone")
# SFZ-native libraries, installed verbatim (folder name == install name).
# jlearman.jRhodes3d is stored pre-patched: the ARIA-only opcode prefix_sfz_path=
# (which sfizz ignores -> silent) is already rewritten to default_path=.
SFZ_NATIVE=(SplendidGrandPiano GregSullivan.E-Pianos MTG.SoloSax cowsynth
            OvationGuitar jlearman.jRhodes3d Harp Terkelsen.Marimba)
# Mellotron tape banks (Frank-Ocean vintage tapes): "<mirror folder>|<install name>"
MELLOTRON=("MkII Flute|Mellotron Flute" "MkII Violins|Mellotron Strings" "Combined Choir|Mellotron Choir")

need=0
for n in "${X5D[@]}" "${SFZ_NATIVE[@]}"; do has_sfz "$INST_DIR/$n" || need=1; done
for pair in "${MELLOTRON[@]}"; do has_sfz "$INST_DIR/${pair##*|}" || need=1; done

if [ "$need" -eq 1 ]; then
    echo "Downloading sampled instruments (one archive, ~690 MB)..."
    if curl -fL --retry 2 --max-time 1800 "$SAMPLED" | tar -xz -C "$WORK" \
        && mv "$WORK/Sonora-Instruments-Sampled-main" "$WORK/sampled"; then
        for n in "${X5D[@]}"; do install_tree "$WORK/sampled/converted/$n" "$n"; done
        for n in "${SFZ_NATIVE[@]}"; do install_tree "$WORK/sampled/$n" "$n"; done
        for pair in "${MELLOTRON[@]}"; do
            src="${pair%%|*}"; name="${pair##*|}"
            install_tree "$WORK/sampled/Mellotron-SFZ/Mellotron/$src" "$name"
            # Standardise the SFZ name to the install name (as the menu expects).
            [ -f "$INST_DIR/$name/$src.sfz" ] && mv "$INST_DIR/$name/$src.sfz" "$INST_DIR/$name/$name.sfz"
        done
    else
        echo "  WARNING: sampled mirror clone failed — those instruments fall back to GM."
    fi
else
    echo "Sampled instruments already present — skipping."
fi

# --- Sonora-Instruments-Orchestra -------------------------------------------------
# VCSL idiophones/electrophones, pre-converted SFZ (VCSL labels middle C as C3).
VCSL=("Vibraphone" "DX Piano" "Clavinet" "Glockenspiel" "Tubular Bells" "Kalimba" "Balafon")

need=0
for n in VPO VSCO2 "${VCSL[@]}"; do has_sfz "$INST_DIR/$n" || need=1; done

if [ "$need" -eq 1 ]; then
    echo "Downloading orchestral instruments (one archive, ~1.3 GB)..."
    if curl -fL --retry 2 --max-time 3600 "$ORCHESTRA" | tar -xz -C "$WORK" \
        && mv "$WORK/Sonora-Instruments-Orchestra-main" "$WORK/orchestra"; then
        # Real orchestra: strings + woodwinds + brass (SOLO-sustain SFZs used).
        install_tree "$WORK/orchestra/VPO" "VPO"
        # VSCO2 CE brass sustains (Trumpet/Horn/Trombone/Tuba).
        install_tree "$WORK/orchestra/VSCO2" "VSCO2"
        for n in "${VCSL[@]}"; do install_tree "$WORK/orchestra/converted/$n" "$n"; done
    else
        echo "  WARNING: orchestra mirror clone failed — those instruments fall back to GM."
    fi
else
    echo "Orchestral instruments already present — skipping."
fi

echo "Done. Sampled instruments are in instruments/sampled/."
