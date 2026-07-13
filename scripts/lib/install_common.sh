#!/bin/bash
# Shared install logic for Sonora, sourced by:
#   - scripts/mac/install.sh            (clone -> installed app, build from source)
#   - scripts/pkg/pkg_user_setup.sh     (.pkg postinstall -> installed backend)
#   - scripts/mac/build_pkg.sh          (only for logging helpers)
#
# The installed layout mirrors the repo so the Python backend's relative-path
# assumptions hold (pipeline/synthesis/synthesizer.py walks up to find resources/ and bin/):
#
#   ~/Library/Application Support/Sonora/
#     ├── src/backend/            cli/ + pipeline/ + .venv/ + bin/
#     ├── resources/              soundfonts, instruments, plugins, fxclips
#     └── scripts/                mac/ (setup_*.sh + uninstall.sh) + lib/ + pkg/
#
# The C++ app finds this via resolver "Stage 3" (see VoiceToInstrument.cpp).
# Everything here is idempotent: re-running converges without clobbering user data.

# Canonical install root. Overridable for testing, but the compiled-in resolver
# only looks at the canonical path, so a real end-to-end install must use it.
INSTALL_ROOT="${SONORA_INSTALL_ROOT:-$HOME/Library/Application Support/Sonora}"

# ---- logging -----------------------------------------------------------------
if [ -t 1 ]; then
    _C_BLUE=$'\033[0;34m'; _C_GREEN=$'\033[0;32m'; _C_YELLOW=$'\033[1;33m'
    _C_RED=$'\033[0;31m'; _C_NC=$'\033[0m'
else
    _C_BLUE=''; _C_GREEN=''; _C_YELLOW=''; _C_RED=''; _C_NC=''
fi
sonora_info() { echo "${_C_BLUE}ℹ${_C_NC} $1"; }
sonora_ok()   { echo "${_C_GREEN}✓${_C_NC} $1"; }
sonora_warn() { echo "${_C_YELLOW}⚠${_C_NC} $1"; }
sonora_err()  { echo "${_C_RED}✗${_C_NC} $1" >&2; }

# sonora_confirm "prompt" -> 0 for yes. Honors SONORA_ASSUME_YES=1 (--yes).
sonora_confirm() {
    [ "${SONORA_ASSUME_YES:-0}" = "1" ] && return 0
    local reply
    read -r -p "$1 [Y/n] " reply
    case "$reply" in [Nn]*) return 1 ;; *) return 0 ;; esac
}

# ---- python selection --------------------------------------------------------
# numpy<2 (pinned in requirements.txt) has no wheels for Python 3.13+, so we must
# install into a 3.10-3.12 interpreter. Echoes a usable interpreter or returns 1.
sonora_find_python() {
    # Bundled relocatable CPython (shipped inside the .pkg, synced by
    # sonora_sync_payload) — a fresh Mac needs no Homebrew/system Python at all.
    if [ -x "$INSTALL_ROOT/python/bin/python3" ]; then
        echo "$INSTALL_ROOT/python/bin/python3"
        return 0
    fi
    local candidates=(python3.12 python3.11 python3.10)
    local search_dirs=(/opt/homebrew/bin /usr/local/bin)
    local py d
    for py in "${candidates[@]}"; do
        if command -v "$py" >/dev/null 2>&1; then command -v "$py"; return 0; fi
    done
    for d in "${search_dirs[@]}"; do
        for py in "${candidates[@]}"; do
            if [ -x "$d/$py" ]; then echo "$d/$py"; return 0; fi
        done
    done
    # Generic python3 only if it happens to be 3.10-3.12.
    if command -v python3 >/dev/null 2>&1 \
        && python3 -c 'import sys; raise SystemExit(0 if (3,10)<=sys.version_info[:2]<=(3,12) else 1)' 2>/dev/null; then
        command -v python3; return 0
    fi
    return 1
}

# Sets SONORA_PY to a usable interpreter, offering `brew install python@3.12`.
sonora_ensure_python() {
    SONORA_PY="$(sonora_find_python)"
    if [ -n "$SONORA_PY" ]; then
        sonora_ok "Using Python: $SONORA_PY ($("$SONORA_PY" --version 2>&1))"
        return 0
    fi
    sonora_warn "No Python 3.10-3.12 found. Sonora's audio pipeline needs numpy<2,"
    sonora_warn "which has no wheels for Python 3.13+."
    if command -v brew >/dev/null 2>&1; then
        if sonora_confirm "Install python@3.12 with Homebrew now?"; then
            brew install python@3.12 || { sonora_err "brew install python@3.12 failed."; return 1; }
            SONORA_PY="$(sonora_find_python)"
            if [ -n "$SONORA_PY" ]; then sonora_ok "Using Python: $SONORA_PY"; return 0; fi
        fi
    fi
    sonora_err "Install Python 3.10-3.12 (e.g. 'brew install python@3.12') and re-run."
    return 1
}

# ---- venv --------------------------------------------------------------------
# Create/refresh the venv at the install root. Idempotent via a requirements
# checksum stamp: unchanged requirements + a working import => skip.
sonora_create_venv() {
    local backend="$INSTALL_ROOT/src/backend"
    local venv="$backend/.venv"
    local req="$backend/pipeline/requirements.txt"
    local stamp="$venv/.requirements.sha256"
    [ -f "$req" ] || { sonora_err "requirements.txt missing at $req"; return 1; }
    local want; want="$(shasum -a 256 "$req" | awk '{print $1}')"

    if [ -x "$venv/bin/python3" ] && [ -f "$stamp" ] && [ "$(cat "$stamp")" = "$want" ] \
        && "$venv/bin/python3" -c 'import librosa, pedalboard, numpy' >/dev/null 2>&1; then
        sonora_ok "Python environment already up to date — skipping."
        return 0
    fi

    sonora_ensure_python || return 1
    sonora_info "Creating Python environment (a few minutes on first run)..."
    rm -rf "$venv"
    "$SONORA_PY" -m venv "$venv" || { sonora_err "venv creation failed."; return 1; }
    "$venv/bin/python3" -m pip install --upgrade pip >/dev/null 2>&1 || true
    local log="$venv/pip-install.log"
    if ! "$venv/bin/python3" -m pip install -r "$req" >"$log" 2>&1; then
        rm -f "$stamp"   # so a re-run retries the install
        sonora_err "pip install failed. Full log: $log"
        return 1
    fi
    echo "$want" > "$stamp"
    sonora_ok "Python environment ready."
}

# ---- payload copy ------------------------------------------------------------
# Copy backend code, resources, and scripts from a source root (clone or unpacked
# payload) into the install root. Never deletes user/runtime data: --delete is
# scoped to the backend source tree only; resources and bin merge.
sonora_sync_payload() {
    local src="$1"
    [ -d "$src/src/backend" ] || { sonora_err "payload has no src/backend at: $src"; return 1; }
    mkdir -p "$INSTALL_ROOT"
    sonora_info "Copying backend, resources, and scripts to $INSTALL_ROOT ..."

    # Backend code: prune stale .py on upgrade, but keep venv/caches/engine/output.
    rsync -a --delete \
        --exclude '/.venv' --exclude '__pycache__' --exclude '/build_engine' \
        --exclude '/output' --exclude '/bin' \
        "$src/src/backend/" "$INSTALL_ROOT/src/backend/"

    # Engine binaries: merge only, so an already-installed sfizz_render is preserved.
    if [ -d "$src/src/backend/bin" ]; then
        mkdir -p "$INSTALL_ROOT/src/backend/bin"
        rsync -a "$src/src/backend/bin/" "$INSTALL_ROOT/src/backend/bin/"
    fi
    mkdir -p "$INSTALL_ROOT/src/backend/output"

    # Resources: merge, no delete (keep downloaded content + user drop-ins).
    rsync -a "$src/resources/" "$INSTALL_ROOT/resources/"

    # Scripts self-anchor to their parent's parent, i.e. the install root.
    rsync -a --delete "$src/scripts/" "$INSTALL_ROOT/scripts/"

    # Bundled runtimes (fresh-Mac support, mirroring the Windows installer):
    #   python/  relocatable CPython 3.12 — sonora_find_python prefers it
    #   bin/     self-contained fluidsynth (+lib/) and static ffmpeg/ffprobe —
    #            the backend's _resolve_native_tool finds them at <root>/bin/
    if [ -d "$src/python" ]; then
        rsync -a "$src/python/" "$INSTALL_ROOT/python/"
    fi
    if [ -d "$src/bin" ]; then
        rsync -a "$src/bin/" "$INSTALL_ROOT/bin/"
    fi
    sonora_ok "Payload copied."
}

# ---- content downloads -------------------------------------------------------
# Run each setup_*.sh best-effort against the install root. Any single failure
# degrades one feature but never aborts the install; re-run to retry.
sonora_download_content() {
    local sdir="$INSTALL_ROOT/scripts/mac"
    sonora_info "Downloading instruments, soundfonts, and plugins."
    sonora_info "This is the large step — expect 1-2 GB and several minutes."
    _sonora_run_setup() {  # <script> <label> [loud]
        local script="$1" label="$2" loud="${3:-0}"
        if [ ! -f "$sdir/$script" ]; then sonora_warn "$script missing — skipping $label."; return; fi
        sonora_info "→ $label ..."
        if bash "$sdir/$script"; then
            sonora_ok "$label done."
        elif [ "$loud" = "1" ]; then
            sonora_warn "$label FAILED. This provides the General MIDI fallback voice;"
            sonora_warn "without it, synthesis is degraded. Re-run the installer to retry."
        else
            sonora_warn "$label failed (feature degrades gracefully). Re-run to retry."
        fi
    }
    _sonora_run_setup setup_soundfont.sh           "SoundFonts (GM fallback + drums)" 1
    _sonora_run_setup setup_instruments.sh         "FreePats SFZ instruments"
    _sonora_run_setup setup_instruments_hq.sh      "HQ instruments (Rhodes, Salamander piano)"
    _sonora_run_setup setup_instruments_sampled.sh "Sampled instruments"
    _sonora_run_setup setup_plugins.sh             "VST3 synth plugins"
    _sonora_run_setup setup_effects.sh             "Reverb effect plugin"
}

# ---- sfizz engine ------------------------------------------------------------
# Ensure the sfizz render engine exists at the install root. Best-effort: the app
# falls back to the SoundFont engine if this is missing.
sonora_ensure_sfizz() {
    local bin="$INSTALL_ROOT/src/backend/bin/sfizz_render"
    if [ -x "$bin" ]; then sonora_ok "sfizz render engine present."; return 0; fi
    if command -v cmake >/dev/null 2>&1 && command -v git >/dev/null 2>&1; then
        sonora_info "Building the sfizz render engine (one-time, a few minutes)..."
        if bash "$INSTALL_ROOT/scripts/mac/setup_engine.sh"; then
            sonora_ok "sfizz engine built."
        else
            sonora_warn "sfizz build failed — the app uses the SoundFont engine instead."
        fi
    else
        sonora_warn "cmake/git unavailable — skipping sfizz engine (SoundFont fallback used)."
    fi
}

# ---- app bundle install ------------------------------------------------------
# Copy Sonora.app into /Applications (or ~/Applications) and clear quarantine so
# Gatekeeper does not block first launch. Sets SONORA_APP_PATH.
sonora_install_app() {
    local app_src="$1"
    [ -d "$app_src" ] || { sonora_err "app bundle not found: $app_src"; return 1; }
    local dest="/Applications"
    if [ ! -w "$dest" ]; then
        dest="$HOME/Applications"; mkdir -p "$dest"
        sonora_warn "/Applications is not writable — installing to $dest instead."
    fi
    sonora_info "Installing Sonora.app to $dest ..."
    rm -rf "$dest/Sonora.app"
    ditto "$app_src" "$dest/Sonora.app" || { sonora_err "failed to copy the app bundle."; return 1; }
    xattr -dr com.apple.quarantine "$dest/Sonora.app" 2>/dev/null || true
    SONORA_APP_PATH="$dest/Sonora.app"
    sonora_ok "Installed: $SONORA_APP_PATH"
}
