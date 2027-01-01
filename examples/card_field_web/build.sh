#!/usr/bin/env bash
set -euo pipefail

# Builds the card field for the browser into dist/: the Wasm module and its TypeScript SDK,
# the browser host and its shaders, and two fonts from this machine.
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
OUT="$ROOT/examples/card_field_web/dist"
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

echo "== Building card field WASM + TypeScript SDK =="
"$HIRSEL" sdk ts "$ROOT/examples/card_field_web" --target wasm32-unknown-unknown -o "$DIST/sdk"

echo "== Staging browser host runtime and shaders =="
cp "$ROOT"/ui_host_web/web/*.js "$DIST/web/"
cp "$ROOT/ui_host_web/web/shaders/uber.wgsl" "$DIST/web/shaders/"
(cd "$ROOT" && "$HIRSEL" build ui_host_web --gpu post.gpu.json -o "$DIST/web/shaders/post.json")
cp "$ROOT/examples/card_field_web/index.html" "$DIST/"

# text.ttf is the panel's face, digits.ttf the numbers on the cards. The first pair found is
# used; with neither, the page runs on the built-in geometric face.
echo "== Copying system TTF fonts =="
copy_first() {
  local dest="$1"; shift
  for src in "$@"; do
    if [ -f "$src" ]; then cp "$src" "$DIST/fonts/$dest"; return 0; fi
  done
  echo "no font found for $dest; the built-in face is used" >&2
}
copy_first text.ttf \
  "/System/Library/Fonts/Supplemental/Arial.ttf" \
  "/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf"
copy_first digits.ttf \
  "/System/Library/Fonts/Supplemental/DIN Alternate Bold.ttf" \
  "/System/Library/Fonts/Supplemental/Arial Bold.ttf" \
  "/usr/share/fonts/truetype/liberation/LiberationSans-Bold.ttf"

if [ -e "$OUT" ]; then mv "$OUT" "$PRIOR"; fi
mv "$DIST" "$OUT"

echo "Built web bundle in $OUT:"
ls -lh "$OUT" "$OUT/sdk"

