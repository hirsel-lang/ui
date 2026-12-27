#!/usr/bin/env bash
# Rebuild with the pinned Zig in a private workspace so this test
# cannot silently repin an archive in the caller's checkout.
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd -P)"
cd "$root"
python3 ui_host_darwin/native/pin-archives.py
mkdir -p target
stage="$(mktemp -d "$root/target/rebuild.XXXXXX")"
trap 'rm -rf "$stage"' EXIT
cp -R ui_text ui_edit ui_core ui_host_darwin shaders hosts native "$stage/"
mkdir -p "$stage/tools/pyra"
cp tools/pyra/macos-bindings "$stage/tools/pyra/"
cat >"$stage/hirsel.hdata" <<'HDATA'
pkg_v1.Workspace(
    members: ["ui_text", "ui_edit", "ui_core", "ui_host_darwin"],
)
HDATA
cd "$stage"
"${HIRSEL:-hirsel}" lock .
./ui_host_darwin/native/build.sh
for file in ui_host_darwin/native/aarch64-apple-darwin/*.a ui_host_darwin/hirsel.hdata; do
    if ! cmp "$root/$file" "$file"; then
        echo "Stale Darwin build. Rebuild ui_host_darwin with its native/build.sh and commit the new pins." >&2
        exit 1
    fi
done
echo "Darwin archives match their native sources."
