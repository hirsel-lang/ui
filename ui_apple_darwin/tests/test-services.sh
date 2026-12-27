#!/usr/bin/env bash
# No system prompts or signing identities. The entire app, package and
# installed Pyra profile live in this fresh temporary directory.
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
cd "$root"
mkdir -p target
stage="$(mktemp -d "$root/target/apple-test.XXXXXX")"
trap 'rm -rf "$stage"' EXIT
export HIRSEL="${HIRSEL:-$(command -v hirsel)}"
export PREFIX="$stage/prefix"
export HIRSEL_NO_RESIDENT=1
# What the consumer may reach: the window, the GPU and each Apple service.
consumer=sha256:39b3f62d9875c1033514e7591d30b63f9770dd9b1bfc2a0e33df073b56811e15
# What the acceptance app may reach: the window, GPU, text and authentication archives and four Apple services.
acceptance=sha256:27879a18584aed578984d8fdac81756d307e77c2c105c5e7f82e4763d34e40bb
# Test the shipped interpreter even when CI or the developer uses newer Bash.
/bin/bash -euo pipefail <<'FEATURE_TEST'
. ui_apple_darwin/host/features.sh
HIRSEL_PHOTO_LIBRARY=false
apple_features ""
test "${#APPLE_FLAGS[@]}" = 0
HIRSEL_PHOTO_LIBRARY=true apple_features ""
test "${APPLE_FLAGS[*]}" = "-DHIRSEL_PHOTO_LIBRARY"
apple_features audio,hotkeys
test "${APPLE_FLAGS[*]}" = "-DHIRSEL_AUDIO -DHIRSEL_HOTKEYS -DHIRSEL_EXTRA_SERVICES"
for invalid in audio, audio,,camera camera,camera ,audio unknown; do
    if apple_features "$invalid" 2>/dev/null; then exit 1; fi
done
FEATURE_TEST
mode="--with-swift-services"
if [ "$#" -eq 0 ]; then set -- "$mode"; fi
swift_args=(-swift-version 6 -warnings-as-errors -parse-as-library)
app_args=()
for flag in "$@"; do
    case "$flag" in
        --with-swift-services) ;;
        --with-google-sign-in) mode="$flag"; app_args+=(--google) ;;
        --with-photo-library) swift_args+=(-D HIRSEL_PHOTO_LIBRARY); app_args+=(--photos) ;;
        --with-device-services)
            # shellcheck source=ui_apple_darwin/host/features.sh
            . ui_apple_darwin/host/features.sh
            apple_features all
            swift_args+=(-D HIRSEL_ALL_TESTS "${APPLE_FLAGS[@]}")
            app_args+=(--devices)
            ;;
        *) echo "usage: $0 [--with-google-sign-in] [--with-photo-library] [--with-device-services]" >&2; exit 2 ;;
    esac
done
xcrun swiftc "${swift_args[@]}" \
    ui_apple_darwin/host/*.swift ui_apple_darwin/tests/*.swift -o "$stage/HostTests"
"$stage/HostTests"
"$root/tools/pyra/install.sh" "$@"
mkdir -p "$stage/work/consumer"
cp -R ui_core ui_edit ui_text ui_host_darwin ui_apple_darwin "$stage/work/"
cd "$stage/work"
cat >hirsel.hdata <<'HDATA'
pkg_v1.Workspace(
    members: ["ui_text", "ui_edit", "ui_core", "ui_host_darwin", "ui_apple_darwin", "consumer"],
)
HDATA
cp ui_apple_darwin/tests/consumer.hirsel consumer/main.hirsel
cat >consumer/hirsel.hdata <<'HDATA'
pkg_v1.Package(
    name: "local/apple_test", version: "0.1.0", min_hirsel: "0.6.0", charge: ChargeV1,
    sources: [("main.hirsel", "main")],
    dependencies: [
        ("ui_core", Path(package: "hirsel.ai/ui_core", major: 0, path: "../ui_core", authority: [])),
        ("mac", Path(package: "hirsel.ai/ui_host_darwin", major: 0, path: "../ui_host_darwin", authority: [Foreign])),
        ("apple", Path(package: "hirsel.ai/ui_apple_darwin", major: 0, path: "../ui_apple_darwin", authority: [Foreign])),
    ],
    program: Some(Program(grants: Some([
        Foreign("hirsel.ai/ui_host_darwin@0/host/DarwinWin"),
        Foreign("hirsel.ai/ui_host_darwin@0/host/DarwinGpu"),
        Foreign("hirsel.ai/ui_apple_darwin@0/store/DarwinStore"),
        Foreign("hirsel.ai/ui_apple_darwin@0/keychain/DarwinKeychain"),
        Foreign("hirsel.ai/ui_apple_darwin@0/google/DarwinGoogleSignIn"),
        Foreign("hirsel.ai/ui_apple_darwin@0/photos/DarwinPhotos"),
        Foreign("hirsel.ai/ui_apple_darwin@0/camera/DarwinCamera"),
        Foreign("hirsel.ai/ui_apple_darwin@0/microphone/DarwinMicrophone"),
        Foreign("hirsel.ai/ui_apple_darwin@0/audio/DarwinAudio"),
        Foreign("hirsel.ai/ui_apple_darwin@0/screen/DarwinScreenCapture"),
        Foreign("hirsel.ai/ui_apple_darwin@0/location/DarwinLocation"),
        Foreign("hirsel.ai/ui_apple_darwin@0/bluetooth/DarwinBluetooth"),
        Foreign("hirsel.ai/ui_apple_darwin@0/contacts/DarwinContacts"),
        Foreign("hirsel.ai/ui_apple_darwin@0/contact_exchange/DarwinContactExchange"),
        Foreign("hirsel.ai/ui_apple_darwin@0/calendar/DarwinCalendar"),
        Foreign("hirsel.ai/ui_apple_darwin@0/spotlight/DarwinSpotlight"),
        Foreign("hirsel.ai/ui_apple_darwin@0/icloud/DarwinICloud"),
        Foreign("hirsel.ai/ui_apple_darwin@0/hotkeys/DarwinHotKeys"),
        Foreign("hirsel.ai/ui_apple_darwin@0/registration/DarwinRegistration"),
        Foreign("hirsel.ai/ui_apple_darwin@0/resolver/DarwinResolver"),
    ]))),
)
HDATA
cat >consumer/pyra.toml <<TOML
[app]
name = "Swift Fixture"
identifier = "local.hirsel.swift-fixture-$(uuidgen)"
[macos]
swift_services = true
minimum_system_version = "26.0"
[macos.info]
LSUIElement = true
TOML
if [ "$mode" = --with-google-sign-in ]; then
    sed -i '' 's/^swift_services = true$/google_sign_in = true/' consumer/pyra.toml
    sed -i '' '/^\[macos.info\]/i\
url_schemes = ["com.googleusercontent.apps.123-fixture"]
' consumer/pyra.toml
    echo 'GIDClientID = "123-fixture.apps.googleusercontent.com"' >>consumer/pyra.toml
fi

# Outside the bundle the loader stops the program before it runs.
"$HIRSEL" lock .
"$HIRSEL" build consumer -o plain --approve "$consumer"
if ./plain >plain.log 2>&1; then
    echo "The consumer started without its services library" >&2
    exit 1
fi
grep -q 'Library not loaded: @executable_path/../Frameworks/libHirselAppleServices.dylib' plain.log
app="target/bundle/macos/Swift Fixture.app"
exe="$app/Contents/MacOS/consumer"
lib="$app/Contents/Frameworks/libHirselAppleServices.dylib"
pyra="$PREFIX/bin/pyra"
if "$pyra" build consumer --no-register --no-sign --approve "$consumer" >unsigned.log 2>&1; then
    echo "Expected unsigned Swift services to be refused" >&2
    exit 1
fi
grep -q 'requires signing' unsigned.log
"$pyra" build consumer --no-register --approve "$consumer"
codesign --verify --strict --deep "$app"
codesign --verify --strict "$lib"
otool -L "$exe" >linked.txt
grep -q '@executable_path/../Frameworks/libHirselAppleServices.dylib' linked.txt
if [ "$mode" = --with-google-sign-in ]; then
    test -f "$app/Contents/Resources/HirselLicenses/GoogleSignIn-iOS.txt"
    # Check that signing preserved the whole bundle validated by the installer.
    bundle=GoogleSignIn_GoogleSignIn.bundle
    diff -qr "$PREFIX/share/pyra"/google-*/Resources/"$bundle" "$app/Contents/Resources/$bundle"
else
    test ! -e "$app/Contents/Resources/GoogleSignIn_GoogleSignIn.bundle"
fi
if [ "${HIRSEL_TEST_NO_METAL:-0}" != 1 ]; then "$exe" ${app_args[@]+"${app_args[@]}"}; fi
if [ "$mode" = --with-google-sign-in ]; then
    # Compile the actual manual test app against the installed SDK. Its
    # --smoke branch only renders a hidden window and routes synthetic replies.
    mkdir "$stage/acceptance"
    (
        cd "$stage/acceptance"
        PYRA="$pyra" "$root/ui_apple_darwin/tests/create-acceptance.sh" test_services \
            "local.hirsel.test-$(uuidgen)" 123-fixture.apps.googleusercontent.com hirsel.fixture
        "$pyra" build test_services --no-register --approve "$acceptance"
        signed="target/bundle/macos/Test Services.app"
        "$pyra" doctor test_services --signed-app "$signed"
        if [ "${HIRSEL_TEST_NO_METAL:-0}" != 1 ]; then "$signed/Contents/MacOS/test_services" --smoke; fi
    )
fi

# An unexpected change to the installed library must fail the signing
# policy, even when the path and name are still correct.
lib_dir="$(find "$PREFIX/share/pyra" -name libHirselAppleServices.dylib -type f | head -1)"
printf 'changed' >>"$lib_dir"
if "$pyra" build consumer --no-register --approve "$consumer" >changed.log 2>&1; then
    echo "Unexpected signature for changed host" >&2
    exit 1
fi
grep -q 'Exec grant' changed.log
codesign --verify --strict --deep "$app"
test ! -e "target/bundle/macos/.Swift Fixture.pyra"
echo "Swift services bundle tests passed."
