#!/bin/bash
# Sonora uninstaller.
#
# Removes the installed app and its support directory. Your PROJECTS
# (~/Documents/Sonora) are never touched.
#
# Usage: scripts/mac/uninstall.sh [--yes] [--purge]
#   --yes     don't prompt for confirmation
#   --purge   also remove app settings/session (~/Library/Sonora)

set -uo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
# Works both from the repo (scripts/lib/…) and from the installed copy.
if [ -f "$SCRIPT_DIR/../lib/install_common.sh" ]; then
    # shellcheck source=../lib/install_common.sh
    source "$SCRIPT_DIR/../lib/install_common.sh"
else
    INSTALL_ROOT="$HOME/Library/Application Support/Sonora"
    sonora_info() { echo "ℹ $1"; }
    sonora_ok()   { echo "✓ $1"; }
    sonora_warn() { echo "⚠ $1"; }
    sonora_err()  { echo "✗ $1" >&2; }
    sonora_confirm() { [ "${SONORA_ASSUME_YES:-0}" = "1" ] && return 0; local r; read -r -p "$1 [y/N] " r; case "$r" in [Yy]*) return 0;; *) return 1;; esac; }
fi

PURGE=0
for arg in "$@"; do
    case "$arg" in
        --yes|-y) export SONORA_ASSUME_YES=1 ;;
        --purge)  PURGE=1 ;;
        -h|--help) grep '^#' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
        *) sonora_warn "Ignoring unknown argument: $arg" ;;
    esac
done

echo "=========================================="
echo "  Uninstalling Sonora"
echo "=========================================="
echo ""

APP_PATHS=("/Applications/Sonora.app" "$HOME/Applications/Sonora.app")
echo "This will remove:"
for p in "${APP_PATHS[@]}"; do [ -d "$p" ] && echo "  - $p"; done
[ -d "$INSTALL_ROOT" ] && echo "  - $INSTALL_ROOT"
[ "$PURGE" = "1" ] && [ -d "$HOME/Library/Sonora" ] && echo "  - $HOME/Library/Sonora (settings)"
echo ""
echo "Your projects in ~/Documents/Sonora will be kept."
echo ""

if ! sonora_confirm "Proceed?"; then
    sonora_info "Cancelled — nothing was removed."
    exit 0
fi

# Quit a running instance gracefully before deleting the bundle.
if pgrep -x Sonora >/dev/null 2>&1; then
    sonora_info "Quitting the running Sonora instance..."
    osascript -e 'tell application "Sonora" to quit' >/dev/null 2>&1 || true
    for _ in $(seq 1 20); do pgrep -x Sonora >/dev/null 2>&1 || break; sleep 0.5; done
    pgrep -x Sonora >/dev/null 2>&1 && pkill -x Sonora 2>/dev/null || true
fi

for p in "${APP_PATHS[@]}"; do
    if [ -d "$p" ]; then rm -rf "$p" && sonora_ok "Removed $p"; fi
done
if [ -d "$INSTALL_ROOT" ]; then rm -rf "$INSTALL_ROOT" && sonora_ok "Removed $INSTALL_ROOT"; fi
if [ "$PURGE" = "1" ] && [ -d "$HOME/Library/Sonora" ]; then
    rm -rf "$HOME/Library/Sonora" && sonora_ok "Removed settings ($HOME/Library/Sonora)"
fi

echo ""
sonora_ok "Sonora uninstalled."
if [ -d "$HOME/Documents/Sonora" ]; then
    echo "Your projects are still at: ~/Documents/Sonora"
fi
