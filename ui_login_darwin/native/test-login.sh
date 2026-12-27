#!/usr/bin/env bash
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
cd "$root"
mkdir -p target
stage=$(mktemp -d "$root/target/login-test.XXXXXX")
trap 'rm -rf "$stage"' EXIT
# What the client may reach: the window, the GPU and browser login.
client=sha256:075e92549859e68a61bb31aca93096546d66a7342cd94825e709966cd7a0a54b
compiler="${HIRSEL:-hirsel}"
"$compiler" inspect ui_host_darwin --foreign-header hirsel.ai/ui_host_darwin@0/win_native > "$stage/hdarw_abi.h"
"$compiler" inspect ui_login_darwin --foreign-header hirsel.ai/ui_login_darwin@0/login_native > "$stage/hdarl_abi.h"
xcrun clang -Wall -Werror -fblocks -I"$stage" ui_login_darwin/native/test-login.m \
    ui_login_darwin/native/aarch64-apple-darwin/libhirsel_darwin_login.a \
    ui_host_darwin/native/aarch64-apple-darwin/libhirsel_darwin_{win,gpu}.a \
    -framework AppKit -framework CoreVideo -framework Metal -framework AuthenticationServices \
    -framework CoreImage -framework UniformTypeIdentifiers -framework UserNotifications \
    -o "$stage/login"
"$stage/login"
# Compile a real consumer too. The positive request targets a deliberately
# absent channel so the OS cannot open a browser during the test.
cp -R ui_core ui_edit ui_text ui_host_darwin ui_login_darwin "$stage/"
mkdir "$stage/client"
cat >"$stage/hirsel.hdata" <<'HDATA'
pkg_v1.Workspace(
    members: ["ui_text", "ui_edit", "ui_core", "ui_host_darwin", "ui_login_darwin", "client"],
)
HDATA
cat >"$stage/client/hirsel.hdata" <<'HDATA'
pkg_v1.Package(
    name: "local/login_test", version: "0.1.0", min_hirsel: "0.6.0", charge: ChargeV1,
    sources: [("main.hirsel", "main")],
    dependencies: [
        ("mac", Path(package: "hirsel.ai/ui_host_darwin", major: 0, path: "../ui_host_darwin", authority: [Foreign])),
        ("web", Path(package: "hirsel.ai/ui_login_darwin", major: 0, path: "../ui_login_darwin", authority: [Foreign, Random])),
    ],
    program: Some(Program(grants: Some([
        Foreign("hirsel.ai/ui_host_darwin@0/host/DarwinWin"),
        Foreign("hirsel.ai/ui_host_darwin@0/host/DarwinGpu"),
        Foreign("hirsel.ai/ui_login_darwin@0/login/DarwinWebAuthentication"),
        Random,
    ]))),
)
HDATA
cat >"$stage/client/main.hirsel" <<'HIRSEL'
pub fn main(
    windows: Foreign[mac.host.DarwinWin], gpu: Foreign[mac.host.DarwinGpu],
    web_auth: Foreign[web.login.DarwinWebAuthentication], r: Random,
) -> Result[(), ()] waits {
    let mut options = mac.host.window_options(400, 200)
    options.visible = false
    let Ok(take w) = mac.host.open_window_with_options(windows, gpu, "Login", options, []) else { return Error(()) }
    if !web.login.install(web_auth, w, 7) { return Error(()) }
    let mut req = web.login.Request(
        authorization_url: "http://provider.test/login", client_id: "demo",
        redirect_uri: "org.example.demo:/oauth", scopes: ["openid", "email"],
        ephemeral: true, expected_issuer: "",
    )
    let Error(InvalidRequest) = web.login.authorize(w, 8, 1, r, req) else { return Error(()) }
    req.authorization_url = "https://provider.test/login"
    let Error(Unavailable) = web.login.authorize(w, 8, 1, r, req) else { return Error(()) }
    Ok(())
}
HIRSEL
(cd "$stage" && "$compiler" lock . && "$compiler" build client -o consumer --approve "$client")
if [ "${HIRSEL_TEST_NO_METAL:-0}" != 1 ]; then "$stage/consumer"; fi
