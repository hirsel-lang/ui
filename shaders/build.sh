#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."

case "${1:-}" in
    --check) exec node shaders/check.mjs ;;
    "") ;;
    *) echo "usage: shaders/build.sh [--check]" >&2; exit 2 ;;
esac
mkdir -p ui_host_web/target
tmp=$(mktemp -d ui_host_web/target/shaders.XXXXXXXX)
trap 'rm -rf "$tmp"' EXIT

for pass in scene opaque post; do
    "${HIRSEL:-hirsel}" build ui_host_web --gpu "$pass.gpu.json" -o "$tmp/$pass.json"
done
for pass in scene ui paint opaque post; do
    "${HIRSEL:-hirsel}" build ui_host_web --gpu "${pass}_vulkan.gpu.json" -o "$tmp/$pass.vulkan.json"
done
for pass in scene opaque frames; do
    "${HIRSEL:-hirsel}" build ui_host_web --gpu "${pass}_metal.gpu.json" -o "$tmp/$pass.metal.json"
done
"${HIRSEL:-hirsel}" build ui_host_web --gpu post.gpu.json --emit metal -o "$tmp/post.metal.json"
node shaders/check.mjs "$tmp"
mv "$tmp"/*.{vulkan,metal}.json shaders/
mv "$tmp"/{scene,opaque,post}.json ui_host_web/web/shaders/
node shaders/vulkan.mjs "$tmp/shader_spv_embedded.h" ui_host_linux/vulkan/shaders.hirsel
