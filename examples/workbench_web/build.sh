#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
OUT="$ROOT/examples/workbench_web/dist"
HIRSEL="${HIRSEL:-hirsel}"

# Everything goes to a fresh directory that takes the place of the last build only when all of it
# worked.
DIST="$(mktemp -d "$OUT.new.XXXXXX")"
PRIOR="$DIST.prior"
finish() {
    if [ -e "$PRIOR" ] && [ ! -e "$OUT" ]; then mv "$PRIOR" "$OUT"; fi
    rm -rf "$DIST" "$PRIOR"
}
trap finish EXIT
chmod 755 "$DIST"
mkdir -p "$DIST/web/shaders" "$DIST/fonts"

echo "== Building Hirsel Studio Workbench WASM + TypeScript SDK =="
"$HIRSEL" sdk ts "$ROOT/examples/workbench_web" --target wasm32-unknown-unknown -o "$DIST/sdk"

echo "== Staging browser host runtime and shaders =="
cp "$ROOT"/ui_host_web/web/*.js "$DIST/web/"
cp "$ROOT/ui_host_web/web/shaders/uber.wgsl" "$DIST/web/shaders/"
(cd "$ROOT" && "$HIRSEL" build ui_host_web --gpu post.gpu.json -o "$DIST/web/shaders/post.json")
cp "$ROOT/examples/workbench_web/index.html" "$DIST/"

echo "== Generating the local interaction viewer =="
node "$ROOT/tools/studio/lab.mjs" report --output "$DIST/interactions/index.html"

echo "== Copying system TTF fonts for pure-Hirsel Windfoil rendering =="
if [[ "$(uname -s)" == Darwin ]]; then
    # Use the local system faces for the development preview only.
    fonts="/System/Library/Fonts/Supplemental"
    cp "$fonts/Arial.ttf" "$DIST/fonts/regular.ttf"
    cp "$fonts/Arial Bold.ttf" "$DIST/fonts/bold.ttf"
    cp "$fonts/Arial Italic.ttf" "$DIST/fonts/italic.ttf"
    cp "$fonts/Andale Mono.ttf" "$DIST/fonts/mono.ttf"
else
    fonts="/usr/share/fonts/truetype"
    cp "$fonts/liberation/LiberationSans-Regular.ttf" "$DIST/fonts/regular.ttf"
    cp "$fonts/liberation/LiberationSans-Bold.ttf" "$DIST/fonts/bold.ttf"
    cp "$fonts/liberation/LiberationSans-Italic.ttf" "$DIST/fonts/italic.ttf"
    mono="$fonts/noto/NotoSansMono-Regular.ttf"
    if [ ! -f "$mono" ]; then mono="$fonts/liberation/LiberationMono-Regular.ttf"; fi
    cp "$mono" "$DIST/fonts/mono.ttf"
fi

if [ -e "$OUT" ]; then mv "$OUT" "$PRIOR"; fi
mv "$DIST" "$OUT"

echo "Built web bundle in $OUT:"
ls -lh "$OUT" "$OUT/sdk"

