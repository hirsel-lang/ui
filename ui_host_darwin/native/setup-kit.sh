# shellcheck shell=bash
# Sourced by the archive builds and the isolated native tests.
# Hirsel ships no C toolchain. Zig carries clang and Darwin headers, so one pinned
# release gives the same archive bytes on Linux and macOS without an Xcode SDK.
# Defines darwin_cc and darwin_ar and creates a fresh stage directory for the caller.
ZIG="${ZIG:-zig}"
zig_version=0.16.0
if [ "$("$ZIG" version 2>/dev/null)" != "$zig_version" ]; then
    echo "Building Darwin archives needs Zig $zig_version on PATH, or its path in ZIG" >&2
    exit 1
fi
darwin_cc() {
    "$ZIG" cc -target aarch64-macos.26.0 -D_FORTIFY_SOURCE=0 -fstack-protector \
        -fno-sanitize=undefined -fno-ident -fno-autolink -g0 "$@"
}
darwin_ar() { # archive object...
    ZERO_AR_DATE=1 "$ZIG" ar --format=darwin rcsD "$@"
}
stage="$(mktemp -d "${TMPDIR:-/tmp}/hirsel-darwin.XXXXXX")"
trap 'rm -rf "${stage:?}"' EXIT
