#!/usr/bin/env bash
# Exercise the installed commands in an isolated workspace. No access prompts,
# interactive windows, real signing identities, Launch Services or submissions.
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
cd "$root"
/usr/bin/python3 -I -B -S tools/pyra/tests/test_project.py
mkdir -p target
stage="$(mktemp -d "$root/target/project-test.XXXXXX")"
trap 'rm -rf "$stage"' EXIT
export HIRSEL="${HIRSEL:-$(command -v hirsel)}"
export PREFIX="$stage/prefix"
export HIRSEL_NO_RESIDENT=1
"$root/tools/pyra/install.sh" --with-apple-services=audio,hotkeys
pyra="$PREFIX/bin/pyra"
# What each generated app may reach on this Mac: the window, GPU and text archives, then also maps and viewer.
# The playback app adds the audio and hotkeys services with their bundle library.
starter=sha256:f79b9173482f2f7c042e2732f6d52a7a22ef914d804a7675530cac790f93ebc2
plugged=sha256:327b9a11809953b9237ce12c310b4673b60c7eeb88b35e1ade68e2426f722960
sandboxed=sha256:4e0e8063bd98e4c1ee971c5e4f0b351493a4e261ab9052b89a08b2502ee61da9
playback=sha256:fefc9e57b528ed77cdc6723a01e1721d0196d82190aa9334df511cf8cd2c5c34
mkdir -p "$stage/work space"
cd "$stage/work space"

reject() {
    local expected="$1"
    shift
    if "$@" >"$stage/rejection.txt" 2>&1; then
        echo "Command unexpectedly succeeded: $*" >&2
        exit 1
    fi
    grep -Fq -- "$expected" "$stage/rejection.txt" || { cat "$stage/rejection.txt" >&2; exit 1; }
}

"$pyra" doctor
reject "NAME" "$pyra" create ../escape
reject "Unknown or duplicate plugin" "$pyra" create bogus --features maps,maps
reject "Unknown or duplicate plugin" "$pyra" create bogus --features unknown
test ! -e bogus
"$pyra" create local_app --platform macos
reject "already exists" "$pyra" create local_app
cd local_app
"$pyra" doctor
test "$(grep -c 'Foreign("' app/hirsel.hdata)" -eq 3
"$pyra" build --no-register --approve "$starter"
codesign --verify --strict "target/bundle/macos/Local App.app"
"$pyra" doctor --signed-app "target/bundle/macos/Local App.app"
lib="$(find vendor/ui_host_darwin/native -name 'libhirsel_darwin_maps.a' -print)"
cp "$lib" "$stage/map.a"
printf 'changed' >>"$lib"
reject 'expected' "$pyra" doctor
cp "$stage/map.a" "$lib"
cp PrivacyInfo.xcprivacy "$stage/privacy"
echo ' ' >>PrivacyInfo.xcprivacy
reject 'Signed resource' "$pyra" doctor --signed-app "target/bundle/macos/Local App.app"
cp "$stage/privacy" PrivacyInfo.xcprivacy
if [ "${HIRSEL_TEST_NO_METAL:-0}" != 1 ]; then /usr/bin/python3 -I -S "$root/tools/pyra/tests/watch.py" "$pyra" "$PWD" "$starter"; fi

cp app/view.hirsel "$stage/user.hirsel"
cp app/main.hirsel "$stage/entry.hirsel"
sed -i '' 's/^plugins = .*/plugins = ["maps", "viewer"]/' pyra.toml
reject 'pyra sync' "$pyra" doctor
reject 'pyra sync' "$pyra" build --no-register
echo 'broken syntax' >>app/view.hirsel
reject 'LANG-5 expected' "$pyra" sync
cmp app/main.hirsel "$stage/entry.hirsel"
cp "$stage/user.hirsel" app/view.hirsel
"$pyra" sync
cmp app/view.hirsel "$stage/user.hirsel"
grep -q 'DarwinMaps' app/hirsel.hdata
if grep -q 'DarwinLocation\|DarwinControls' app/hirsel.hdata; then exit 1; fi
if grep -q 'NSLocation' pyra.toml; then exit 1; fi
"$pyra" doctor
cp app/plugins.hirsel "$stage/plugins.hirsel"
echo '// edited' >>app/plugins.hirsel
reject 'local edits' "$pyra" sync
cp "$stage/plugins.hirsel" app/plugins.hirsel
if [ "${HIRSEL_TEST_NO_METAL:-0}" != 1 ]; then "$pyra" preview --smoke --approve "$plugged"; fi
test ! -e 'target/preview/bundle/macos/.Local App.pyra'
"$pyra" distribute --ad-hoc --approve "$plugged"
codesign -dvvvv "target/distribution/bundle/macos/Local App.app" 2>&1 | grep 'runtime'
cd ..

"$pyra" create sandboxed --sandbox
sed -i '' 's/^plugins = .*/plugins = ["maps", "viewer"]/' sandboxed/pyra.toml
cp sandboxed/pyra.toml "$stage/before-sync.toml"
"$pyra" sync sandboxed
"$pyra" doctor sandboxed > "$stage/guidance"
cmp sandboxed/pyra.toml "$stage/before-sync.toml"
grep -q 'com.apple.security.network.client' "$stage/guidance"
grep -q 'com.apple.security.files.user-selected.read-only' "$stage/guidance"
cat >>sandboxed/pyra.toml <<'PERMISSIONS'
"com.apple.security.network.client" = true
"com.apple.security.files.user-selected.read-only" = true
PERMISSIONS
"$pyra" build sandboxed --no-register --approve "$sandboxed"
signed="target/bundle/macos/Sandboxed.app"
"$pyra" doctor sandboxed --signed-app "$signed" > "$stage/checked"
if grep -q 'If the app needs' "$stage/checked"; then exit 1; fi
codesign --force --sign - "$signed"
reject 'Signed entitlements' "$pyra" doctor sandboxed --signed-app "$signed"

"$pyra" create check_access --features camera --sandbox
reject NSCameraUsageDescription "$pyra" doctor check_access
grep -q -- '--with-apple-services=camera' "$stage/rejection.txt"
grep -q '"com.apple.security.device.camera" = true' check_access/pyra.toml
"$pyra" create capture --features microphone --sandbox --usage 'microphone=Record a voice note when you press Record.'
grep -q 'NSMicrophoneUsageDescription = "Record a voice note when you press Record."' capture/pyra.toml
grep -q '"com.apple.security.device.audio-input" = true' capture/pyra.toml
grep -q '"com.apple.security.device.microphone" = true' capture/pyra.toml

# The complete capability set must type-check. No service is invoked.
all="documents,folders,bookmarks,preferences,storage,system,resources,images,printing,maps,viewer,webview,video,auth,login"
all+=",store,photos,keychain,google,camera,microphone,audio,screen,location,bluetooth,contacts,calendar,spotlight,icloud,hotkeys"
"$pyra" create everything --features "$all"
grep -q NSPrivacyAccessedAPICategoryUserDefaults everything/PrivacyInfo.xcprivacy
reject 'iCloud' "$pyra" doctor everything
"$pyra" create playback --features audio,hotkeys
"$pyra" doctor playback
if [ "${HIRSEL_TEST_NO_METAL:-0}" != 1 ]; then "$pyra" run playback --smoke --approve "$playback"; fi
reject 'Developer ID' "$pyra" distribute playback
reject 'keychain-profile' "$pyra" distribute playback --notarize
reject 'keychain-profile' "$pyra" distribute playback --keychain-profile test
reject 'not allowed' "$pyra" distribute playback --ad-hoc --notarize --keychain-profile test
"$pyra" distribute playback --ad-hoc --dry-run
test ! -e target/distribution
"$pyra" distribute playback --ad-hoc --approve "$playback"
(
    cd target/distribution
    shasum -c Playback-local.zip.sha256
    ditto -x -k Playback-local.zip extracted
    app="extracted/Playback.app"
    codesign --verify --deep --strict "$app"
    codesign --verify --strict "$app/Contents/Frameworks/libHirselAppleServices.dylib"
    if [ "${HIRSEL_TEST_NO_METAL:-0}" != 1 ]; then "$app/Contents/MacOS/playback" --smoke; fi
)

# A changed template or tool is refused. build uses the same pinned Exec
# policy, including when a project command wraps it.
echo ' ' >>"$PREFIX"/share/pyra/sdk-*/view.hirsel.in
reject 'snapshot changed' "$pyra" create changed
test ! -e changed
echo ' ' >>"$PREFIX/share/pyra/project.pyz"
reject 'installed project tool changed' "$pyra" doctor
echo 'Pyra project and distribution tests passed.'
