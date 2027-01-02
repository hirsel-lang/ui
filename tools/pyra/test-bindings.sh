#!/usr/bin/env bash
# Build the generated files as a real plugin in a disposable workspace.
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
cd "$root"
mkdir -p target
work="$(mktemp -d "$root/target/bindings.XXXXXX")"
trap 'rm -rf "$work"' EXIT
HIRSEL="${HIRSEL:-hirsel}"
generator="$root/tools/pyra/macos-bindings"
# The plugin wire header includes the shared Apple ABI via darwin_objc.h.
cp -R spatial_rtree ui_text ui_edit ui_core ui_widgets ui_app ui_host_darwin native hosts "$work/"
cp -R tools/pyra/tests/bindings "$work/probe"
cd "$work"
cat >hirsel.hdata <<'HDATA'
pkg_v1.Workspace(
    members: ["spatial_rtree", "ui_text", "ui_edit", "ui_core", "ui_widgets", "ui_app", "ui_host_darwin", "probe"],
)
HDATA
cat >probe/hirsel.hdata <<'HDATA'
pkg_v1.Package(
    name: "local/probe", version: "0.1.0", min_hirsel: "0.6.0", charge: ChargeV1,
    sources: [("main.hirsel", "main"), ("probe_api.hirsel", "probe_api"), ("fixture.hirsel", "fixture")],
    foreign: Some([
        ("fixture", Native(symbols: "probe_", thread: Some(Any), archives: [
            ArchiveFile(target: "aarch64-apple-darwin", file: "libprobe.a",
                sha256: "0000000000000000000000000000000000000000000000000000000000000000",
                system: Some(["objc"])),
        ])),
    ]),
    dependencies: [
        ("mac", Path(package: "hirsel.ai/ui_host_darwin", major: 0, path: "../ui_host_darwin", authority: [Foreign])),
        ("ui_core", Path(package: "hirsel.ai/ui_core", major: 0, path: "../ui_core", authority: [])),
    ],
    program: Some(Program(grants: Some([
        Foreign("local/probe@0/main/Probe"),
        Foreign("hirsel.ai/ui_host_darwin@0/host/DarwinWin"),
        Foreign("hirsel.ai/ui_host_darwin@0/host/DarwinGpu"),
    ]))),
)
HDATA
echo 'pub fn register(cap: Foreign[main.Probe]) -> u32 nowait' >probe/fixture.hirsel
reject_binding() {
    if "$generator" "$@" >invalid.log 2>&1; then
        echo "Expected binding failure for $*" >&2
        exit 1
    fi
}
sed 's/"id": 4/"id": 13/' probe/probe_api.json >probe/duplicate.json
reject_binding probe/duplicate.json
grep -q 'unique positive' invalid.log
sed 's/"title", "String"/"title", "Invalid"/' probe/probe_api.json >probe/bad.json
reject_binding probe/bad.json
grep -q 'unknown type' invalid.log
cp probe/probe_api.json probe/main.json
reject_binding probe/main.json
grep -q 'handwritten' invalid.log
"$generator" probe/probe_api.json
echo '// stale' >>probe/native/probe_api.h
reject_binding --check probe/probe_api.json
grep -q 'out of date' invalid.log
"$generator" probe/probe_api.json
"$generator" --check probe/probe_api.json
(
    # shellcheck source=ui_host_darwin/native/setup-kit.sh
    . "$root/ui_host_darwin/native/setup-kit.sh"
    : "${stage:?}"
    "$HIRSEL" lock .
    "$HIRSEL" inspect probe --foreign-header local/probe@0/fixture >"$stage/probe_abi.h"
    darwin_cc -std=c11 -O2 -Wall -Wextra -Werror -Wno-unterminated-string-initialization \
        -fPIC -I"$stage" -I"$work/ui_host_darwin/native" -I"$work/probe/native" \
        -c probe/probe.c -o "$stage/probe.o"
    darwin_ar "$stage/libprobe.a" "$stage/probe.o"
    cp "$stage/libprobe.a" probe/libprobe.a
    digest=$(shasum -a 256 probe/libprobe.a | cut -d' ' -f1)
    sed -E -i '' "s/0{64}/$digest/" probe/hirsel.hdata
)
"$HIRSEL" build probe -o generated
./generated
echo "Generated plugin tests passed."
