#!/bin/bash
# Builds the sfizz_render CLI (the SFZ multisample render engine) into bin/.
# This is the engine that renders the high-quality modern instruments. If this
# build is skipped or fails, the app still works — it falls back to the
# FluidSynth/SoundFont path (see backend/pipeline/synthesis/synthesizer.py).
#
# Requires: git, cmake, and a C++ toolchain (Xcode Command Line Tools on macOS).
# sfizz is LGPL/BSD; we invoke its standalone render CLI as a subprocess (same
# arm's-length pattern as the fluidsynth CLI).
set -e

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
BIN_DIR="$ROOT/src/backend/bin"
WORK_DIR="$ROOT/src/backend/build_engine"
mkdir -p "$BIN_DIR"

if [ -x "$BIN_DIR/sfizz_render" ]; then
    echo "sfizz_render already built in bin/ — skipping."
    exit 0
fi

for tool in git cmake; do
    command -v "$tool" >/dev/null 2>&1 || { echo "ERROR: '$tool' is required to build sfizz_render."; exit 1; }
done

mkdir -p "$WORK_DIR" && cd "$WORK_DIR"
# sfizz source comes from our self-hosted snapshot (submodules already vendored,
# so no --recursive): https://github.com/RyanSierra06/Sonora-BuildTools (sfizz/).
# Sparse checkout skips the Windows CI payloads also stored in that repo; plain
# clone is the fallback for old gits.
MIRROR="https://github.com/RyanSierra06/Sonora-BuildTools.git"
if [ ! -f mirror/sfizz/CMakeLists.txt ]; then
    echo "Fetching sfizz source (self-hosted snapshot)..."
    rm -rf mirror
    if ! { git clone --depth 1 --filter=blob:none --sparse --quiet "$MIRROR" mirror \
           && git -C mirror sparse-checkout set sfizz; }; then
        rm -rf mirror
        git clone --depth 1 --quiet "$MIRROR" mirror
    fi
fi

# Warning suppressions needed to build sfizz's bundled deps (simde / atomic_queue)
# under recent Apple clang (which promotes some warnings to default errors).
FLAGS="-Wno-nan-infinity-disabled -Wno-missing-template-arg-list-after-template-kw -Wno-error"

echo "Configuring sfizz_render..."
cmake -S mirror/sfizz -B sfizz_build \
    -DSFIZZ_RENDER=ON -DSFIZZ_JACK=OFF -DSFIZZ_VST=OFF -DSFIZZ_LV2=OFF -DSFIZZ_AU=OFF \
    -DSFIZZ_SHARED=OFF -DSFIZZ_DEMOS=OFF -DSFIZZ_DEVTOOLS=OFF \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_OSX_ARCHITECTURES="$(uname -m)" \
    -DCMAKE_CXX_FLAGS="$FLAGS" -DCMAKE_C_FLAGS="$FLAGS"

echo "Building sfizz_render (a few minutes)..."
cmake --build sfizz_build --target sfizz_render -j4

BIN=$(find sfizz_build -name sfizz_render -type f | head -1)
if [ -z "$BIN" ]; then
    echo "ERROR: sfizz_render build did not produce a binary."
    exit 1
fi
cp "$BIN" "$BIN_DIR/sfizz_render"
chmod +x "$BIN_DIR/sfizz_render"
echo "Done. sfizz_render installed at bin/sfizz_render"
