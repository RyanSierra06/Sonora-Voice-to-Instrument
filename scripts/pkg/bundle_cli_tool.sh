#!/bin/bash
# bundle_cli_tool.sh <binary> <dest-dir> — make a CLI tool self-contained.
#
# Copies <binary> into <dest-dir>/ and every non-system dylib it (transitively)
# links into <dest-dir>/lib/, then rewrites all load paths to be self-relative
# (@executable_path/lib, @loader_path) and ad-hoc re-signs everything (arm64
# refuses to run binaries whose signature no longer matches after editing).
#
# Used at package time to ship Homebrew-built tools (fluidsynth) inside the
# installer so a fresh Mac — no Homebrew, nothing installed — can run them.
# "System" libraries (/usr/lib, /System) are left alone: they exist everywhere.
set -euo pipefail

SRC_BIN="${1:?usage: bundle_cli_tool.sh <binary> <dest-dir>}"
DEST="${2:?usage: bundle_cli_tool.sh <binary> <dest-dir>}"

[ -f "$SRC_BIN" ] || { echo "ERROR: no such binary: $SRC_BIN" >&2; exit 1; }
mkdir -p "$DEST/lib"

TOOL_NAME="$(basename "$SRC_BIN")"
cp -f "$SRC_BIN" "$DEST/$TOOL_NAME"
chmod u+w,+x "$DEST/$TOOL_NAME"

# Non-system dependencies of a Mach-O file (absolute paths only; the loader
# resolves @loader_path/@rpath entries relative to files we already copied).
deps_of() {
    otool -L "$1" | tail -n +2 | awk '{print $1}' \
        | grep -Ev '^(/usr/lib/|/System/)' | grep -E '^/' || true
}

# Breadth-first copy of the dylib closure, dereferencing symlinks (brew's
# lib/*.dylib are usually symlinks into Cellar/).
queue=("$DEST/$TOOL_NAME")
copied=""   # newline list of basenames already in lib/
while [ "${#queue[@]}" -gt 0 ]; do
    current="${queue[0]}"; queue=("${queue[@]:1}")
    while IFS= read -r dep; do
        [ -n "$dep" ] || continue
        base="$(basename "$dep")"
        if ! printf '%s\n' "$copied" | grep -qxF "$base"; then
            real="$(python3 -c "import os,sys;print(os.path.realpath(sys.argv[1]))" "$dep")"
            [ -f "$real" ] || { echo "ERROR: dependency not found: $dep" >&2; exit 1; }
            cp -f "$real" "$DEST/lib/$base"
            chmod u+w "$DEST/lib/$base"
            copied="$copied$base"$'\n'
            queue+=("$DEST/lib/$base")
        fi
    done < <(deps_of "$current")
done

# Rewrite load commands: the tool points at @executable_path/lib/<name>; the
# dylibs point at @loader_path/<name> (they all sit together in lib/).
rewrite() {
    local file="$1" prefix="$2"
    while IFS= read -r dep; do
        [ -n "$dep" ] || continue
        install_name_tool -change "$dep" "$prefix/$(basename "$dep")" "$file" 2>/dev/null
    done < <(deps_of "$file")
}
rewrite "$DEST/$TOOL_NAME" "@executable_path/lib"
for lib in "$DEST/lib/"*.dylib; do
    [ -f "$lib" ] || continue
    install_name_tool -id "@loader_path/$(basename "$lib")" "$lib" 2>/dev/null
    rewrite "$lib" "@loader_path"
done

# Ad-hoc re-sign everything we touched (required on Apple Silicon).
for f in "$DEST/lib/"*.dylib "$DEST/$TOOL_NAME"; do
    [ -f "$f" ] || continue
    codesign --force -s - "$f" 2>/dev/null
done

# Verify: no absolute non-system references remain anywhere in the bundle.
leftovers=0
for f in "$DEST/$TOOL_NAME" "$DEST/lib/"*.dylib; do
    [ -f "$f" ] || continue
    bad="$(deps_of "$f")"
    [ -z "$bad" ] || { echo "ERROR: $f still references: $bad" >&2; leftovers=1; }
done
[ "$leftovers" -eq 0 ] || exit 1

n="$(ls "$DEST/lib" | wc -l | tr -d ' ')"
echo "bundled $TOOL_NAME + $n dylibs into $DEST (self-contained)"
