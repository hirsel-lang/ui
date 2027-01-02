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

for pass in scene post; do
    "${HIRSEL:-hirsel}" build ui_host_web --gpu "$pass.gpu.json" -o "$tmp/$pass.json"
done
for pass in scene ui opaque post; do
    "${HIRSEL:-hirsel}" build ui_host_web --gpu "${pass}_vulkan.gpu.json" -o "$tmp/$pass.vulkan.json"
done
node shaders/check.mjs "$tmp"
mv "$tmp"/*.vulkan.json shaders/
mv "$tmp"/{scene,post}.json ui_host_web/web/shaders/
