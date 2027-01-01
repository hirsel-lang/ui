#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
OUT="$ROOT/examples/chat_web/dist"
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

echo "== Building the chat examples WASM + TypeScript SDK =="
"$HIRSEL" sdk ts "$ROOT/examples/chat_web" --target wasm32-unknown-unknown -o "$DIST/sdk"

echo "== Staging browser host runtime and shaders =="
cp "$ROOT"/ui_host_web/web/*.js "$DIST/web/"
cp "$ROOT/ui_host_web/web/shaders/uber.wgsl" "$DIST/web/shaders/"
(cd "$ROOT" && "$HIRSEL" build ui_host_web --gpu post.gpu.json -o "$DIST/web/shaders/post.json")
cp "$ROOT/examples/chat_web/index.html" "$DIST/"

echo "== Copying system TTF fonts for pure-Hirsel Windfoil rendering =="
fonts="/usr/share/fonts/truetype"
cp "$fonts/liberation/LiberationSans-Regular.ttf" "$DIST/fonts/regular.ttf"
cp "$fonts/liberation/LiberationSans-Bold.ttf" "$DIST/fonts/bold.ttf"
cp "$fonts/liberation/LiberationSans-Italic.ttf" "$DIST/fonts/italic.ttf"
mono="$fonts/noto/NotoSansMono-Regular.ttf"
if [ ! -f "$mono" ]; then mono="$fonts/liberation/LiberationMono-Regular.ttf"; fi
cp "$mono" "$DIST/fonts/mono.ttf"

if [ -e "$OUT" ]; then mv "$OUT" "$PRIOR"; fi
mv "$DIST" "$OUT"

echo "Built web bundle in $OUT:"
ls -lh "$OUT" "$OUT/sdk"

