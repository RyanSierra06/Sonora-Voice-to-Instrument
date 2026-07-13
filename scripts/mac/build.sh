#!/bin/bash

# Build script for Sonora with JUCE

set -e

echo "=========================================="
echo "Building Sonora - Multi-Track Recorder"
echo "=========================================="
echo ""

# Navigate to repo root (this script lives in scripts/mac/)
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/../.." && pwd)"
cd "$REPO_ROOT"

# Never build as root. A build run under sudo/root writes root-owned files into
# build/; afterwards every normal build fails at link time ("ld: can't write output
# file") because it can't overwrite them. Refuse to run as root.
if [ "$(id -u)" -eq 0 ]; then
    echo "ERROR: Do not run this script with sudo or as root."
    echo "  A root build leaves root-owned files in build/ that block later builds."
    echo "  Re-run as your normal user:  ./scripts/mac/build.sh"
    exit 1
fi

# Heal a build tree poisoned by an earlier root build. The linker can't overwrite a
# root-owned Sonora.app, but we own build/Sonora_artefacts, so we can rename the stale
# bundle aside (a rename needs write only on the parent dir — no password), freeing the
# path for a fresh, correctly-owned build. Foreign files beyond the bundle need root to
# clear, so we stop with the exact command in that case.
ME="$(id -un)"
sonora_foreign_in_build() {
    [ -d build ] && find build -mindepth 1 ! -user "$ME" ! -path '*.stale-*' -print 2>/dev/null | head -1
}
if [ -n "$(sonora_foreign_in_build)" ]; then
    echo "⚠ build/ has artefacts owned by another user (from an earlier 'sudo' build)."
    for stale in build/Sonora_artefacts/Sonora.app build/Sonora_artefacts/Release/Sonora.app; do
        if [ -e "$stale" ] && [ "$(stat -f '%Su' "$stale" 2>/dev/null)" != "$ME" ]; then
            if mv "$stale" "$stale.stale-$$" 2>/dev/null; then
                echo "  Parked stale bundle: $stale (delete later: sudo rm -rf '$stale'.stale-*)"
            fi
        fi
    done
    if [ -n "$(sonora_foreign_in_build)" ]; then
        echo "ERROR: build/ still has files owned by another user — root is required to remove them:"
        echo "    $(sonora_foreign_in_build)"
        echo ""
        echo "  A previous build ran as root. Clean the build tree and re-run:"
        echo "    sudo rm -rf build && ./scripts/mac/build.sh"
        exit 1
    fi
    echo "✓ Cleared stale root-owned artefacts — continuing."
fi

# Check if JUCE exists
JUCE_FOUND=false
JUCE_DIR=""

# Check for JUCE submodule
if [ -d "modules/juce/modules/juce_audio_basics" ]; then
    JUCE_DIR="$REPO_ROOT/modules/juce"
    JUCE_FOUND=true
    echo "✓ Found JUCE submodule"
fi

# Check Homebrew location
if [ "$JUCE_FOUND" = false ] && [ -d "/opt/homebrew/share/juce/modules/juce_audio_basics" ]; then
    JUCE_DIR="/opt/homebrew/share/juce"
    JUCE_FOUND=true
    echo "✓ Found JUCE in Homebrew location"
fi

# If JUCE not found, try to clone it
if [ "$JUCE_FOUND" = false ]; then
    echo ""
    echo "JUCE not found. Attempting to clone JUCE..."
    echo ""
    
    if command -v git &> /dev/null; then
        # Create modules directory if it doesn't exist
        mkdir -p modules
        
        # Try to clone JUCE
        if [ ! -d "modules/juce" ]; then
            echo "Cloning JUCE from GitHub..."
            git clone --depth 1 --branch 8.0.12 https://github.com/juce-framework/JUCE.git modules/juce 2>&1 || {
                echo ""
                echo "ERROR: Could not clone JUCE automatically."
                echo ""
                echo "Please install JUCE manually:"
                echo "  Option 1: git clone https://github.com/juce-framework/JUCE.git modules/juce"
                echo "  Option 2: Download from https://juce.com and extract to modules/juce"
                echo "  Option 3: Set JUCE_DIR when running cmake: cmake -DJUCE_DIR=/path/to/juce .."
                echo ""
                exit 1
            }
        fi
        
        if [ -d "modules/juce/modules/juce_audio_basics" ]; then
            JUCE_DIR="$REPO_ROOT/modules/juce"
            JUCE_FOUND=true
            echo "✓ JUCE cloned successfully"
        fi
    else
        echo "ERROR: git not found. Cannot clone JUCE automatically."
        echo ""
        echo "Please install JUCE manually:"
        echo "  git clone https://github.com/juce-framework/JUCE.git modules/juce"
        echo "  Or download from https://juce.com"
        echo ""
        exit 1
    fi
fi

if [ "$JUCE_FOUND" = false ]; then
    echo ""
    echo "ERROR: JUCE is required but not found!"
    echo ""
    echo "Please install JUCE:"
    echo "  git clone https://github.com/juce-framework/JUCE.git modules/juce"
    echo ""
    exit 1
fi

echo ""

# Create build directory if it doesn't exist
mkdir -p build
cd build

# Run CMake
echo "Configuring with CMake..."
if [ -n "$JUCE_DIR" ] && [ ! -d "modules/juce/modules/juce_audio_basics" ]; then
    cmake .. -DJUCE_DIR="$JUCE_DIR" || {
        echo ""
        echo "CMake configuration failed!"
        echo "Make sure you have all dependencies installed:"
        echo "  brew install portaudio cmake"
        exit 1
    }
else
    cmake .. || {
        echo ""
        echo "CMake configuration failed!"
        exit 1
    }
fi

echo ""

# Build
echo "Building application..."
CPU_COUNT=$(sysctl -n hw.ncpu 2>/dev/null || echo 4)
make -j$CPU_COUNT || {
    echo ""
    echo "Build failed!"
    exit 1
}

# Keep the unsuffixed bundle path pointing at the freshly built Release bundle via a symlink
# (see run.sh for the full rationale — never a stale copy).
if [ -d "Sonora_artefacts/Release/Sonora.app" ]; then
    if [ ! -e "Sonora_artefacts/Sonora.app" ] || [ -L "Sonora_artefacts/Sonora.app" ]; then
        ln -sfn "Release/Sonora.app" "Sonora_artefacts/Sonora.app"
    fi
fi

echo ""
echo "=========================================="
echo "Build complete!"
echo "=========================================="
echo ""
if [ -f "Sonora_artefacts/Release/Sonora.app/Contents/MacOS/Sonora" ]; then
    # Config-suffixed artefact dir (CMAKE_BUILD_TYPE=Release): where the current build ACTUALLY
    # links. Checked before the unsuffixed path so we never point the user at a stale bundle from
    # a different configure.
    echo "Run the application with:"
    echo "  open ./build/Sonora_artefacts/Release/Sonora.app"
    echo ""
    echo "Or:"
    echo "  ./build/Sonora_artefacts/Release/Sonora.app/Contents/MacOS/Sonora"
    echo ""
elif [ -f "Sonora_artefacts/Sonora.app/Contents/MacOS/Sonora" ]; then
    echo "Run the application with:"
    echo "  open ./build/Sonora_artefacts/Sonora.app"
    echo ""
    echo "Or:"
    echo "  ./build/Sonora_artefacts/Sonora.app/Contents/MacOS/Sonora"
    echo ""
elif [ -f "appSonora.app/Contents/MacOS/appSonora" ]; then
    echo "Run the application with:"
    echo "  open ./build/appSonora.app"
    echo ""
    echo "Or:"
    echo "  ./build/appSonora.app/Contents/MacOS/appSonora"
    echo ""
elif [ -f "Sonora.app/Contents/MacOS/Sonora" ]; then
    echo "Run the application with:"
    echo "  open ./build/Sonora.app"
    echo ""
    echo "Or:"
    echo "  ./build/Sonora.app/Contents/MacOS/Sonora"
    echo ""
else
    echo "Run the application from the build directory:"
    echo "  cd build"
    echo ""
fi
