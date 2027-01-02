#!/usr/bin/env bash
# The same checks run locally and on hosted Apple Silicon. No production
# credentials, service accounts, prompts or user-visible windows.
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd -P)"
cd "$root"
mode=auto
google=false
for arg in "$@"; do
    case "$arg" in
        --require-metal) mode=required ;;
        --without-metal) mode=off ;;
        --with-google) google=true ;;
        *) echo "usage: $0 [--require-metal | --without-metal] [--with-google]" >&2; exit 2 ;;
    esac
done
export HIRSEL="${HIRSEL:-$(command -v hirsel)}"
export HIRSEL_NO_RESIDENT=1
mkdir -p target
stage="$(mktemp -d "$root/target/macos-ci.XXXXXX")"
trap 'rm -rf "$stage"' EXIT

# Run one check and record how it ended. A failure does not stop the checks after it.
# --needs NAME, repeatable, names an earlier check whose output this one uses.
# In Actions the failure is also an annotation. Only publish a source location or
# exception class there, never arbitrary log text.
passed=$'\n'
failed=()
not_run=()
macos_check() {
    local name code=0 site needs=() need
    while [ "$1" = --needs ]; do needs+=("$2"); shift 2; done
    name="$1"
    shift
    for need in ${needs[@]+"${needs[@]}"}; do
        case "$passed" in *$'\n'"$need"$'\n'*) continue ;; esac
        not_run+=("$name (needs $need)")
        echo "== $name: not run, needs $need"
        return 0
    done
    if [ "${GITHUB_ACTIONS:-}" = true ]; then echo "::group::$name"; else echo "== $name"; fi
    "$@" 2>&1 | tee "$stage/check.log" || code=$?
    if [ "${GITHUB_ACTIONS:-}" = true ]; then echo "::endgroup::"; fi
    if [ "$code" -eq 0 ]; then
        passed+="$name"$'\n'
        return 0
    fi
    site="$(sed -En \
        -e 's/.*Assertion failed: .*, function ([[:alnum:]_]+), file ([[:alnum:]_.-]+), line ([0-9]+).*/\1 (\2:\3)/p' \
        -e 's#^(.*/)?([[:alnum:]_.-]+\.swift:[0-9]+:[0-9]+): error:.*#\2#p' \
        -e 's/^.*[/ ]([[:alnum:]_.-]+\.swift:[0-9]+): (Fatal error|Assertion failed|Precondition failed).*/\1/p' \
        -e "s/.*uncaught exception '([[:alnum:]_]+)'.*/\\1/p" \
        "$stage/check.log" | tail -1)"
    failed+=("$name (exit $code${site:+ at $site})")
    if [ "${GITHUB_ACTIONS:-}" = true ]; then echo "::error title=$name::Exit $code${site:+ at $site}"; fi
}

"$HIRSEL" --version
xcrun swiftc --version
xcodebuild -version
echo 'import Metal
print(MTLCreateSystemDefaultDevice() == nil ? "unavailable" : "available")' >"$stage/probe.swift"
device="$(xcrun swift "$stage/probe.swift")"
if [ "$mode" = required ] && [ "$device" != available ]; then
    echo "A Metal device is required for this run." >&2
    exit 1
fi
export HIRSEL_TEST_NO_METAL=0
if [ "$mode" = off ] || [ "$device" != available ]; then
    echo '::notice::Running without Metal. Checking CPU goldens, host APIs and signed bundles. GPU and app launch checks require a Metal Mac.'
    export HIRSEL_TEST_NO_METAL=1
fi

macos_check "Locked dependencies" "$HIRSEL" fetch . --locked
macos_check "Darwin archives" tools/ci/verify-darwin.sh
# A package without an archive for this system stops a --workspace run before its first test.
members="$(grep -oE '"[a-z0-9_]+(/[a-z0-9_]+)*"' hirsel.hdata | tr -d '"')"
for member in $members; do
    if grep -q ui_host_linux "$member/hirsel.hdata"; then continue; fi
    if [ -z "$(find "$member" -mindepth 1 -type d -name checks -prune -o -name '*.hirsel' -exec grep -q '^@test' {} ';' -print)" ]; then continue; fi
    macos_check --needs "Locked dependencies" "Tests in $member" \
        "$HIRSEL" test "$member" --all --frozen -j 2 --grant Fs --grant Tasks --grant Clock --grant Random \
        --grant 'Net=Listen 127.0.0.1/32 0-65535;Connect 127.0.0.1/32 1-65535'
done
macos_check "Native services" ui_host_darwin/native/test-services.sh
macos_check "Browser authentication" ui_login_darwin/native/test-login.sh
macos_check "Fonts and emoji" ui_host_darwin/native/test-text.sh
macos_check "Pointer build" ui_host_darwin/native/test-pointer.sh --build-only
macos_check "Trace build" ui_host_darwin/native/test-trace.sh --build-only
macos_check "Desktop host" ui_host_darwin/native/test-desktop.sh
macos_check "Desktop host with sanitizers" ui_host_darwin/native/test-desktop.sh --sanitize
macos_check "Pyra bindings" tools/pyra/test-bindings.sh
macos_check "Pyra bundles" tools/pyra/test-macos.sh

# The same app scenes run everywhere. A GPU-equipped host also runs the
# CPU vs Metal per-pixel comparisons, including an independent golden scene.
screenshots="${HIRSEL_VISUAL_RESULTS:-$stage/out}"
mkdir -p "$stage/out" "$screenshots"
screenshots="$(cd "$screenshots" && pwd -P)"
macos_check "Build visual fixtures" "$HIRSEL" build examples/gpu_diff_darwin -o "$stage/render"
macos_check "Build image comparator" xcrun swiftc -O -swift-version 6 -warnings-as-errors tools/ci/compare-notes.swift -o "$stage/compare-notes"
save_results() {
    if [ "$stage/out" != "$screenshots" ]; then
        cp -R "$stage/out/." "$screenshots/"
    fi
    rm -rf "$stage"
}
trap save_results EXIT
in_stage() { (cd "$stage" && "$@"); }
if [ "$HIRSEL_TEST_NO_METAL" = 0 ]; then
    notes="Notes Metal comparison"
    macos_check --needs "Build visual fixtures" "Metal renderer" in_stage ./render
    mkdir -p "$stage/offline/out"
    cp ui_host_darwin/native/aarch64-apple-darwin/uber.metallib "$stage/offline/out/"
    offline_render() { (cd "$stage/offline" && ../render --metallib); }
    macos_check --needs "Build visual fixtures" "Packaged Metal library" offline_render
    find "$stage/offline/out" -name '*_status.txt' -exec cat {} +
    macos_check --needs "Build visual fixtures" "$notes" in_stage ./render --notes
    find "$stage/out" -name '*_status.txt' -exec cat {} +
else
    notes="Notes CPU renderer"
    macos_check --needs "Build visual fixtures" "$notes" in_stage ./render --notes-cpu
fi
macos_check --needs "Build image comparator" --needs "$notes" "Notes reference images" \
    in_stage ./compare-notes "$root/tools/ci/goldens" out
macos_check "Pyra projects" tools/pyra/test-project.sh
macos_check "Swift services" ui_apple_darwin/tests/test-services.sh
flags=(--with-device-services --with-photo-library)
if "$google"; then flags+=(--with-google-sign-in); fi
macos_check "Optional Apple services" ui_apple_darwin/tests/test-services.sh "${flags[@]}"

if [ "${#failed[@]}" -eq 0 ] && [ "${#not_run[@]}" -eq 0 ]; then
    echo "macOS checks passed."
    exit 0
fi
echo "macOS checks failed:"
for name in ${failed[@]+"${failed[@]}"}; do echo "  failed   $name"; done
for name in ${not_run[@]+"${not_run[@]}"}; do echo "  not run  $name"; done
exit 1
