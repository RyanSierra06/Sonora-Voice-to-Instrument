#!/bin/bash

# Sonora - Complete Build and Run Script
# This script handles everything: dependencies, JUCE setup, building, and running

set -e
set -o pipefail

echo "=========================================="
echo "  SONORA - Multi-Track Audio Recorder"
echo "=========================================="
echo ""

# Colors for output
RED='\033[0;31m'
GREEN='\033[0;32m'
YELLOW='\033[1;33m'
BLUE='\033[0;34m'
NC='\033[0m' # No Color

# Navigate to repo root (this script lives in scripts/mac/)
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/../.." && pwd)"
cd "$REPO_ROOT"

# Function to print colored messages
print_info() {
    echo -e "${BLUE}ℹ${NC} $1"
}

print_success() {
    echo -e "${GREEN}✓${NC} $1"
}

print_warning() {
    echo -e "${YELLOW}⚠${NC} $1"
}

print_error() {
    echo -e "${RED}✗${NC} $1"
}

# Never build as root. A build run under sudo/root writes root-owned files into
# build/; afterwards every normal build fails at link time ("ld: can't write output
# file") because it can't overwrite them. Refuse to run as root so the tree is never
# poisoned in the first place.
if [ "$(id -u)" -eq 0 ]; then
    print_error "Do not run this script with sudo or as root."
    echo "  A root build leaves root-owned files in build/ that block later builds."
    echo "  Re-run as your normal user:  ./scripts/mac/run.sh"
    exit 1
fi

# Check for required commands
print_info "Checking dependencies..."

MISSING_DEPS=()

if ! command -v cmake &> /dev/null; then
    MISSING_DEPS+=("cmake")
fi

if ! command -v make &> /dev/null; then
    MISSING_DEPS+=("make")
fi

if ! command -v git &> /dev/null; then
    MISSING_DEPS+=("git")
fi

if [ ${#MISSING_DEPS[@]} -ne 0 ]; then
    print_error "Missing dependencies: ${MISSING_DEPS[*]}"
    echo ""
    echo "Install missing dependencies:"
    if [[ "$OSTYPE" == "darwin"* ]]; then
        echo "  brew install ${MISSING_DEPS[*]}"
    else
        echo "  sudo apt-get install ${MISSING_DEPS[*]}"
    fi
    exit 1
fi

print_success "All build tools found"

# Check for PortAudio
print_info "Checking for PortAudio..."
if ! pkg-config --exists portaudio-2.0 2>/dev/null && \
   [ ! -f "/opt/homebrew/lib/libportaudio.dylib" ] && \
   [ ! -f "/usr/local/lib/libportaudio.dylib" ] && \
   [ ! -f "/usr/lib/libportaudio.so" ]; then
    print_warning "PortAudio not found"
    echo ""
    echo "Installing PortAudio..."
    if [[ "$OSTYPE" == "darwin"* ]]; then
        if command -v brew &> /dev/null; then
            brew install portaudio || {
                print_error "Failed to install PortAudio. Please install manually: brew install portaudio"
                exit 1
            }
            print_success "PortAudio installed"
        else
            print_error "Homebrew not found. Please install PortAudio manually: brew install portaudio"
            exit 1
        fi
    else
        print_error "Please install PortAudio: sudo apt-get install libportaudio2 libportaudio-dev"
        exit 1
    fi
else
    print_success "PortAudio found"
fi

# Check if JUCE exists
print_info "Checking for JUCE framework..."
JUCE_FOUND=false
JUCE_DIR=""

# Check for JUCE submodule
if [ -d "modules/juce/modules/juce_audio_basics" ]; then
    JUCE_DIR="$REPO_ROOT/modules/juce"
    JUCE_FOUND=true
    print_success "Found JUCE submodule"
fi

# Check Homebrew location
if [ "$JUCE_FOUND" = false ] && [ -d "/opt/homebrew/share/juce/modules/juce_audio_basics" ]; then
    JUCE_DIR="/opt/homebrew/share/juce"
    JUCE_FOUND=true
    print_success "Found JUCE in Homebrew location"
fi

# If JUCE not found, clone it
if [ "$JUCE_FOUND" = false ]; then
    echo ""
    print_warning "JUCE not found. Downloading JUCE framework..."
    echo ""
    
    # Create modules directory if it doesn't exist
    mkdir -p modules
    
    # Try to clone JUCE
    if [ ! -d "modules/juce" ]; then
        print_info "Cloning JUCE from GitHub (this may take a minute)..."
        if git clone --depth 1 --branch 8.0.12 https://github.com/juce-framework/JUCE.git modules/juce 2>&1; then
            if [ -d "modules/juce/modules/juce_audio_basics" ]; then
                JUCE_DIR="$REPO_ROOT/modules/juce"
                JUCE_FOUND=true
                print_success "JUCE downloaded successfully"
            else
                print_error "JUCE download incomplete"
                exit 1
            fi
        else
            print_error "Failed to clone JUCE"
            echo ""
            echo "Please install JUCE manually:"
            echo "  git clone https://github.com/juce-framework/JUCE.git modules/juce"
            echo "  Or download from https://juce.com"
            exit 1
        fi
    fi
fi

if [ "$JUCE_FOUND" = false ]; then
    print_error "JUCE is required but not found!"
    echo ""
    echo "Please install JUCE:"
    echo "  git clone https://github.com/juce-framework/JUCE.git modules/juce"
    exit 1
fi

echo ""

# Incremental build by default — only changed files recompile, so a relaunch is
# seconds instead of the multi-minute clean rebuild. Pass `clean` (./run.sh clean) to
# force a full from-scratch rebuild when CMake inputs changed or the build is wedged.
CLEAN_BUILD=false
if [ "${1:-}" = "clean" ] || [ "${1:-}" = "--clean" ]; then
    CLEAN_BUILD=true
fi

ME="$(id -un)"
# First file in build/ NOT owned by us, ignoring bundles we've already parked
# aside (see the incremental heal below). Empty output means the tree is clean.
sonora_foreign_in_build() {
    [ -d build ] && find build -mindepth 1 ! -user "$ME" ! -path '*.stale-*' -print 2>/dev/null | head -1
}

if [ "$CLEAN_BUILD" = true ]; then
    print_info "Clean rebuild requested — wiping build directory..."
    if [ -d "build" ]; then
        rm -rf build 2>/dev/null || true
    fi
    if [ -d "build" ]; then
        # Leftovers after rm -rf are almost always root-owned files from a past
        # 'sudo' build, which only root can delete — say so instead of pressing on
        # into a build that will fail cryptically at link time.
        print_error "Couldn't fully remove build/ — it contains files owned by another user."
        echo "  A previous build ran as root. Remove the tree with:"
        echo "    sudo rm -rf build"
        echo "  then re-run:  ./scripts/mac/run.sh clean"
        exit 1
    fi
    print_success "Build directory cleaned"
else
    print_info "Incremental build (run './run.sh clean' to force a full rebuild)"
    # Heal a tree poisoned by an earlier root build. The linker can't overwrite a
    # root-owned Sonora.app, but we own build/Sonora_artefacts, so we can rename the
    # stale bundle aside (a rename needs write only on the parent dir — no password),
    # freeing the path for a fresh, correctly-owned build. Foreign files beyond the
    # bundle need root to clear, so we stop with the exact command in that case.
    if [ -n "$(sonora_foreign_in_build)" ]; then
        print_warning "build/ has artefacts owned by another user (from an earlier 'sudo' build)."
        for stale in build/Sonora_artefacts/Sonora.app build/Sonora_artefacts/Release/Sonora.app; do
            if [ -e "$stale" ] && [ "$(stat -f '%Su' "$stale" 2>/dev/null)" != "$ME" ]; then
                mv "$stale" "$stale.stale-$$" 2>/dev/null \
                    && print_info "Parked stale bundle: $stale (delete later: sudo rm -rf '$stale'.stale-*)"
            fi
        done
        if [ -n "$(sonora_foreign_in_build)" ]; then
            print_error "build/ still has files owned by another user — root is required to remove them:"
            echo "    $(sonora_foreign_in_build)"
            echo ""
            echo "  A previous build ran as root. Clean the build tree and re-run:"
            echo "    sudo rm -rf build && ./scripts/mac/run.sh"
            exit 1
        fi
        print_success "Cleared stale root-owned artefacts — continuing."
    fi
fi
echo ""

# Create build directory with proper permissions
mkdir -p build
cd build

# Set permissions on build directory to avoid permission issues
chmod -R u+w . 2>/dev/null || true

# Ensure JUCE build directories exist (workaround for juceaide build issue)
# The juceaide build happens in build/juce/tools/extras/Build/juceaide/
# So we need to create the directory structure there
mkdir -p juce/tools/extras/Build/juceaide/juceaide_artefacts/Custom 2>/dev/null || true
mkdir -p juce/tools/extras/Build/juceaide/CMakeFiles/juceaide.dir 2>/dev/null || true
chmod -R u+w juce 2>/dev/null || true

# Run CMake — only (re)configure when the build isn't configured yet (or on a clean
# build). An already-configured incremental build skips straight to `make`, which still
# picks up changed CMakeLists via its own regeneration if needed.
if [ ! -f "CMakeCache.txt" ]; then
    print_info "Configuring project with CMake..."
    CMAKE_ARGS=()
    if [ -n "$JUCE_DIR" ] && [ ! -d "modules/juce/modules/juce_audio_basics" ]; then
        CMAKE_ARGS+=(-DJUCE_DIR="$JUCE_DIR")
    fi

    # Set SDK path on macOS to avoid permission issues
    if [[ "$OSTYPE" == "darwin"* ]]; then
        SDK_PATH=$(xcrun --show-sdk-path 2>/dev/null)
        if [ -n "$SDK_PATH" ]; then
            CMAKE_ARGS+=(-DCMAKE_OSX_SYSROOT="$SDK_PATH")
        fi
    fi

    if cmake .. "${CMAKE_ARGS[@]}" 2>&1 | tee cmake_output.log; then
        print_success "CMake configuration complete"
    else
        print_error "CMake configuration failed!"
        echo ""
        echo "Check cmake_output.log for details"
        exit 1
    fi
else
    print_success "CMake already configured (incremental) — skipping configure"
fi

echo ""

# Build
print_info "Building application (this may take a few minutes)..."
CPU_COUNT=$(sysctl -n hw.ncpu 2>/dev/null || nproc 2>/dev/null || echo 4)
if make -j$CPU_COUNT 2>&1 | tee build.log; then
    print_success "Build complete!"
else
    print_error "Build failed!"
    echo ""
    echo "Check build.log for details"
    exit 1
fi

# Keep the unsuffixed bundle path (used by Dock icons) pointing at the freshly built Release
# bundle via a symlink — NEVER a copy, which silently goes stale on the next build. Only maintain
# it when absent or already a symlink; a real directory there is a bundle from a different
# configure that we won't clobber silently.
if [ -d "Sonora_artefacts/Release/Sonora.app" ]; then
    if [ ! -e "Sonora_artefacts/Sonora.app" ] || [ -L "Sonora_artefacts/Sonora.app" ]; then
        ln -sfn "Release/Sonora.app" "Sonora_artefacts/Sonora.app"
    fi
fi

echo ""
echo "=========================================="
print_success "Build successful!"
echo "=========================================="
echo ""

# Check if executable exists (handle both bundle and regular executable)
EXECUTABLE=""
APP_BUNDLE=""
if [ -f "appSonora.app/Contents/MacOS/appSonora" ]; then
    EXECUTABLE="./appSonora.app/Contents/MacOS/appSonora"
    APP_BUNDLE="appSonora.app"
    print_success "Found executable: appSonora.app"
elif [ -f "Sonora_artefacts/Release/Sonora.app/Contents/MacOS/Sonora" ]; then
    # Config-suffixed artefact dir (build configured with CMAKE_BUILD_TYPE=Release): this is where
    # the current build ACTUALLY links. Must be checked before the unsuffixed path below, or a
    # stale bundle from a different configure gets launched instead of the freshly built one.
    EXECUTABLE="./Sonora_artefacts/Release/Sonora.app/Contents/MacOS/Sonora"
    APP_BUNDLE="Sonora_artefacts/Release/Sonora.app"
    print_success "Found executable: Sonora_artefacts/Release/Sonora.app"
elif [ -f "Sonora_artefacts/Sonora.app/Contents/MacOS/Sonora" ]; then
    EXECUTABLE="./Sonora_artefacts/Sonora.app/Contents/MacOS/Sonora"
    APP_BUNDLE="Sonora_artefacts/Sonora.app"
    print_success "Found executable: Sonora_artefacts/Sonora.app"
elif [ -f "Sonora.app/Contents/MacOS/Sonora" ]; then
    EXECUTABLE="./Sonora.app/Contents/MacOS/Sonora"
    APP_BUNDLE="Sonora.app"
    print_success "Found executable: Sonora.app"
elif [ -f "Sonora" ]; then
    EXECUTABLE="./Sonora"
    print_success "Found executable: Sonora"
elif [ -f "Sonora_artefacts/JuceLibraryCode/Sonora" ]; then
    EXECUTABLE="./Sonora_artefacts/JuceLibraryCode/Sonora"
    print_success "Found executable in artefacts"
else
    print_error "Executable not found after build!"
    echo ""
    echo "Build may have failed. Check the error messages above."
    echo "Common issues:"
    echo "  - JUCE build errors (try: rm -rf modules/juce && git clone https://github.com/juce-framework/JUCE.git modules/juce)"
    echo "  - Missing dependencies"
    exit 1
fi

# Ask if user wants to run
echo "Ready to launch Sonora!"
echo ""
read -p "Run the application now? (Y/n): " -n 1 -r
echo ""

if [[ $REPLY =~ ^[Nn]$ ]]; then
    echo ""
    echo "To run later, use:"
    echo "  cd build && $EXECUTABLE"
    echo ""
    exit 0
fi

echo ""
print_info "Launching Sonora..."
echo ""

# Quit any Sonora that's already running first. Re-launching while an old instance
# is still alive — especially after a clean rebuild that replaces the .app bundle —
# makes macOS `open` fail with "_LSOpenURLsWithCompletionHandler() fail".
# GRACEFUL quit first (AppleScript -> runs the app's real quit path, including the
# quick save): a pkill'd Sonora skips that AND can leave macOS mic-permission state
# wedged so the NEXT launch deadlocks in Pa_Initialize. pkill only as a last resort.
if pgrep -x Sonora >/dev/null 2>&1; then
    print_info "Quitting a previous Sonora instance..."
    osascript -e 'tell application "Sonora" to quit' >/dev/null 2>&1 || true
    for _ in $(seq 1 20); do
        pgrep -x Sonora >/dev/null 2>&1 || break
        sleep 0.5
    done
    if pgrep -x Sonora >/dev/null 2>&1; then
        print_warning "Graceful quit timed out - force killing"
        pkill -x Sonora 2>/dev/null
        for _ in 1 2 3 4 5 6 7 8; do
            pgrep -x Sonora >/dev/null 2>&1 || break
            sleep 0.5
        done
    fi
fi

# Launch via `open` on the .app bundle so Launch Services properly ACTIVATES the app:
# it comes to the front as the key window immediately, instead of the prolonged Dock
# bounce / non-key window you get when exec'ing the raw binary directly (which left the
# first ~10s of right-click menus unable to hold focus). We already killed any prior
# instance above, so the _LSOpenURLsWithCompletionHandler warning doesn't occur.
if [ -n "$APP_BUNDLE" ] && [ -d "$APP_BUNDLE" ]; then
    open "$APP_BUNDLE"
elif [ -n "$EXECUTABLE" ]; then
    # No bundle (bare executable build) — fall back to a detached direct launch.
    nohup "$EXECUTABLE" >/dev/null 2>&1 &
elif [ -f "Sonora" ]; then
    nohup ./Sonora >/dev/null 2>&1 &
else
    print_error "Executable not found"
    exit 1
fi

print_success "Application launched!"
echo ""
