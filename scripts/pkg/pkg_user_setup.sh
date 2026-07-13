#!/bin/bash
# Per-user backend setup for the .pkg installer. Invoked by scripts/pkg/postinstall
# via `sudo -u <console-user>`, so this runs as the logged-in user. It reuses the
# shared install logic to build the venv and download content into
# ~/Library/Application Support/Sonora (the resolver's Stage-3 location).
set -uo pipefail

# Ensure Homebrew Python/tools are discoverable even under the reduced PATH that
# a sudo-invoked script inherits.
export PATH="/opt/homebrew/bin:/usr/local/bin:/usr/bin:/bin:/usr/sbin:/sbin:$PATH"

STAGE="${1:?usage: pkg_user_setup.sh <payload-staging-dir>}"

# shellcheck source=../lib/install_common.sh
source "$STAGE/scripts/lib/install_common.sh"

# A pkg install has no interactive TTY — never prompt.
export SONORA_ASSUME_YES=1

sonora_info "Installing Sonora backend to $INSTALL_ROOT ..."
sonora_sync_payload "$STAGE" || { sonora_err "payload copy failed"; exit 1; }
sonora_create_venv           || { sonora_err "Python environment setup failed"; exit 1; }
sonora_download_content
sonora_ensure_sfizz
sonora_ok "Backend setup complete."
