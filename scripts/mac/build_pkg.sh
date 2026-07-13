#!/bin/bash
# Build the one-click macOS installer package from a completed build.
#
# Produces dist/Sonora-macOS-<arch>.pkg — a double-clickable installer that:
#   - installs Sonora.app to /Applications, and
#   - stages the backend payload, whose postinstall (running as the logged-in
#     user) builds the Python venv and downloads instrument content into
#     ~/Library/Application Support/Sonora, then clears the app's quarantine.
#
# The venv is NOT shipped (built on the target machine); large instrument/
# soundfont content is downloaded by the postinstall, so only tracked resources
# ride in the package.
#
# Run after: scripts/mac/build.sh && scripts/mac/setup_engine.sh
# Usage: scripts/mac/build_pkg.sh

set -uo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/../.." && pwd)"
# shellcheck source=../lib/install_common.sh
source "$SCRIPT_DIR/../lib/install_common.sh"
cd "$REPO_ROOT" || exit 1

ARCH="$(uname -m)"
VERSION="$(sed -n 's/^project(Sonora VERSION \([0-9.]*\).*/\1/p' CMakeLists.txt)"
[ -n "$VERSION" ] || VERSION="0.1"
DIST="$REPO_ROOT/dist"
PKGROOT="$DIST/pkgroot"
PKGSCRIPTS="$DIST/pkgscripts"
COMPONENT="$DIST/Sonora-component.pkg"
PKG="$DIST/Sonora-macOS-$ARCH.pkg"
STAGE_REL="Library/Application Support/Sonora-installer"

# --- locate build outputs -----------------------------------------------------
APP_SRC="$REPO_ROOT/build/Sonora_artefacts/Release/Sonora.app"
[ -d "$APP_SRC" ] || APP_SRC="$REPO_ROOT/build/Sonora_artefacts/Sonora.app"
if [ ! -d "$APP_SRC" ]; then
    sonora_err "Sonora.app not found under build/. Run scripts/mac/build.sh first."
    exit 1
fi
if [ ! -x "$REPO_ROOT/src/backend/bin/vst_render" ]; then
    sonora_err "src/backend/bin/vst_render missing. Run scripts/mac/build.sh first."
    exit 1
fi
if [ ! -x "$REPO_ROOT/src/backend/bin/sfizz_render" ]; then
    sonora_warn "src/backend/bin/sfizz_render missing — packaging without the sfizz engine"
    sonora_warn "(SoundFont fallback). Run scripts/mac/setup_engine.sh to include it."
fi

# --- assemble the payload root ------------------------------------------------
sonora_info "Assembling package payload ($ARCH, v$VERSION) ..."
rm -rf "$PKGROOT" "$PKGSCRIPTS" "$COMPONENT" "$PKG"
mkdir -p "$PKGROOT/Applications"
ditto "$APP_SRC" "$PKGROOT/Applications/Sonora.app"

# --- make the app self-contained ------------------------------------------------
# The build links Homebrew dylibs (portaudio) by absolute path; a fresh Mac has
# no Homebrew, so the app would die at launch ("library not loaded"). Copy each
# non-system dylib into Contents/Frameworks, rewrite the load command, and
# ad-hoc re-sign (Apple Silicon refuses to run binaries edited after signing).
APP_BIN="$PKGROOT/Applications/Sonora.app/Contents/MacOS/Sonora"
FRAMEWORKS="$PKGROOT/Applications/Sonora.app/Contents/Frameworks"
# Non-system load commands of a Mach-O file. For a dylib, otool -L's first entry
# is the library's own install name (LC_ID_DYLIB) — filter it out via otool -D.
app_deps() {
    local self
    self="$(otool -D "$1" 2>/dev/null | tail -n +2)"
    otool -L "$1" | tail -n +2 | awk '{print $1}' \
        | grep -Ev '^(/usr/lib/|/System/|@)' | { [ -n "$self" ] && grep -vxF "$self" || cat; } || true
}
deps="$(app_deps "$APP_BIN")"
if [ -n "$deps" ]; then
    mkdir -p "$FRAMEWORKS"
    while IFS= read -r dep; do
        base="$(basename "$dep")"
        real="$(python3 -c "import os,sys;print(os.path.realpath(sys.argv[1]))" "$dep")"
        [ -f "$real" ] || { sonora_err "app dependency not found on build machine: $dep"; exit 1; }
        # The dylib itself must not pull in further non-system deps we'd miss.
        sub="$(app_deps "$real")"
        [ -z "$sub" ] || { sonora_err "$base has its own non-system deps ($sub) — extend bundling."; exit 1; }
        cp -f "$real" "$FRAMEWORKS/$base"
        chmod u+w "$FRAMEWORKS/$base"
        install_name_tool -id "@rpath/$base" "$FRAMEWORKS/$base" 2>/dev/null
        install_name_tool -change "$dep" "@executable_path/../Frameworks/$base" "$APP_BIN" 2>/dev/null
        codesign --force -s - "$FRAMEWORKS/$base" 2>/dev/null
        sonora_info "bundled app dylib: $base (was $dep)"
    done <<< "$deps"
    codesign --force -s - "$PKGROOT/Applications/Sonora.app" 2>/dev/null \
        || { sonora_err "re-signing Sonora.app failed"; exit 1; }
    leftover="$(app_deps "$APP_BIN")"
    [ -z "$leftover" ] || { sonora_err "app still references: $leftover"; exit 1; }
fi

STAGE="$PKGROOT/$STAGE_REL"
# Backend code + engines (bin/ ships; venv/caches/scratch do not).
mkdir -p "$STAGE/src/backend"
rsync -a \
    --exclude '/.venv' --exclude '__pycache__' --exclude '/build_engine' --exclude '/output' \
    "$REPO_ROOT/src/backend/" "$STAGE/src/backend/"
# Tracked resources only (large content is downloaded by the postinstall).
mkdir -p "$STAGE/resources"
git ls-files resources | while read -r f; do
    mkdir -p "$STAGE/$(dirname "$f")"
    cp "$REPO_ROOT/$f" "$STAGE/$f"
done
# Scripts (setup_*.sh, lib/, pkg/, uninstall.sh) — self-anchor to the install root.
mkdir -p "$STAGE/scripts"
rsync -a --exclude '__pycache__' "$REPO_ROOT/scripts/" "$STAGE/scripts/"

# Bundled runtimes (fresh-Mac support, the analogue of the Windows installer's
# bundled Python/FluidSynth/ffmpeg). CI stages these into dist/macruntime/ from
# the Sonora-BuildTools mirror:
#   python/                 relocatable CPython 3.12 (python-build-standalone)
#   bin/fluidsynth (+lib/)  self-contained FluidSynth (scripts/pkg/bundle_cli_tool.sh)
#   bin/ffmpeg, bin/ffprobe static arm64 builds
# install_common.sh syncs them to the install root; missing => the pkg falls
# back to system tools exactly as before (fine for local dev builds).
RUNTIME="$REPO_ROOT/dist/macruntime"
if [ -d "$RUNTIME/python" ]; then
    rsync -a "$RUNTIME/python/" "$STAGE/python/"
else
    sonora_warn "dist/macruntime/python missing — pkg will rely on system/Homebrew Python."
fi
if [ -d "$RUNTIME/bin" ]; then
    rsync -a "$RUNTIME/bin/" "$STAGE/bin/"
else
    sonora_warn "dist/macruntime/bin missing — pkg will rely on PATH fluidsynth/ffmpeg."
fi

# --- pkg scripts (postinstall) ------------------------------------------------
mkdir -p "$PKGSCRIPTS"
cp "$SCRIPT_DIR/../pkg/postinstall" "$PKGSCRIPTS/postinstall"
chmod +x "$PKGSCRIPTS/postinstall"

# --- sanity -------------------------------------------------------------------
for required in \
    "$PKGROOT/Applications/Sonora.app/Contents/MacOS/Sonora" \
    "$STAGE/src/backend/cli/cli_convert.py" \
    "$STAGE/src/backend/bin/vst_render" \
    "$STAGE/scripts/lib/install_common.sh" \
    "$STAGE/scripts/mac/uninstall.sh" \
    "$STAGE/scripts/pkg/pkg_user_setup.sh" \
    "$PKGSCRIPTS/postinstall" ; do
    [ -e "$required" ] || { sonora_err "payload is missing: $required"; exit 1; }
done

# --- build the package --------------------------------------------------------
# Mark Sonora.app non-relocatable. pkgbuild defaults app bundles under --root to
# BundleIsRelocatable=true, which makes the installer drop the payload onto any
# existing com.sonora.app that LaunchServices already knows about (e.g. a repo
# build tree) instead of /Applications. Disable it so the app always lands at the
# --install-location path.
COMPONENT_PLIST="$DIST/Sonora-component.plist"
pkgbuild --analyze --root "$PKGROOT" "$COMPONENT_PLIST"
/usr/libexec/PlistBuddy -c "Set :0:BundleIsRelocatable false" "$COMPONENT_PLIST"

sonora_info "Building component package ..."
pkgbuild --root "$PKGROOT" \
         --component-plist "$COMPONENT_PLIST" \
         --scripts "$PKGSCRIPTS" \
         --identifier com.sonora.installer \
         --version "$VERSION" \
         --install-location / \
         "$COMPONENT"
rm -f "$COMPONENT_PLIST"

sonora_info "Building product archive ..."
productbuild --package "$COMPONENT" "$PKG"
rm -f "$COMPONENT"
rm -rf "$PKGROOT" "$PKGSCRIPTS"

echo ""
sonora_ok "Built $PKG"
du -h "$PKG" | awk '{print "  size: "$1}'
