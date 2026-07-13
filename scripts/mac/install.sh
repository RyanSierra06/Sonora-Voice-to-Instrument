#!/bin/bash
# Sonora installer (build from source).
#
# Builds the app and Python backend from this clone and installs Sonora as a
# real, standalone macOS app:
#   - Sonora.app  -> /Applications  (or ~/Applications if not writable)
#   - backend + resources + venv -> ~/Library/Application Support/Sonora
#
# After this finishes you can delete the clone: the app relaunches from the Dock
# with no rebuild. Re-running is safe (idempotent).
#
# Usage: scripts/mac/install.sh [--yes]
#   --yes   don't prompt (assume yes to Homebrew Python install, launch, etc.)

set -uo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/../.." && pwd)"
# shellcheck source=../lib/install_common.sh
source "$SCRIPT_DIR/../lib/install_common.sh"

for arg in "$@"; do
    case "$arg" in
        --yes|-y) export SONORA_ASSUME_YES=1 ;;
        -h|--help) grep '^#' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
        *) sonora_warn "Ignoring unknown argument: $arg" ;;
    esac
done

echo "=========================================="
echo "  Installing Sonora"
echo "=========================================="
echo ""

# --- guards -------------------------------------------------------------------
if [ "$(uname)" != "Darwin" ]; then
    sonora_err "This installer targets macOS. On other systems, build with scripts/mac/build.sh."
    exit 1
fi
if [ "$(id -u)" = "0" ]; then
    sonora_err "Do not run the installer as root — it installs into your home Library."
    exit 1
fi

# --- build --------------------------------------------------------------------
# build.sh handles cmake/make/git/PortAudio/JUCE and is non-interactive.
sonora_info "Building Sonora (this can take several minutes the first time)..."
if ! bash "$SCRIPT_DIR/build.sh"; then
    sonora_err "Build failed. See the output above (and build/build.log)."
    exit 1
fi

APP_SRC="$REPO_ROOT/build/Sonora_artefacts/Release/Sonora.app"
[ -d "$APP_SRC" ] || APP_SRC="$REPO_ROOT/build/Sonora_artefacts/Sonora.app"
if [ ! -d "$APP_SRC" ]; then
    sonora_err "Build reported success but Sonora.app was not found under build/."
    exit 1
fi
if [ ! -x "$REPO_ROOT/src/backend/bin/vst_render" ]; then
    sonora_warn "vst_render engine not found after build — VST instrument rendering may be limited."
fi

# --- sfizz engine in the clone (rides into the payload) -----------------------
sonora_info "Building the sfizz render engine..."
bash "$SCRIPT_DIR/setup_engine.sh" || sonora_warn "sfizz build failed — SoundFont fallback will be used."

# --- install ------------------------------------------------------------------
sonora_sync_payload "$REPO_ROOT" || exit 1
sonora_create_venv                || exit 1
sonora_download_content
sonora_ensure_sfizz
sonora_install_app "$APP_SRC"     || exit 1

# --- done ---------------------------------------------------------------------
echo ""
echo "=========================================="
sonora_ok "Sonora is installed!"
echo "=========================================="
echo ""
echo "  App:      ${SONORA_APP_PATH:-/Applications/Sonora.app}"
echo "  Support:  $INSTALL_ROOT"
echo ""
echo "You can now delete this clone — Sonora runs standalone from the Dock/Finder."
echo "To remove it later, run: scripts/mac/uninstall.sh"
echo ""
if sonora_confirm "Launch Sonora now?"; then
    open "${SONORA_APP_PATH:-/Applications/Sonora.app}"
fi
