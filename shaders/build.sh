#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."

mode=${1:-build}
case "$mode" in
    build|--hirsel|--check) ;;
    *) echo "usage: shaders/build.sh [--hirsel|--check]" >&2; exit 2 ;;
esac
mkdir -p ui_host_web/target
tmp=$(mktemp -d ui_host_web/target/shaders.XXXXXXXX)
trap 'rm -rf "$tmp"' EXIT

if [[ $mode == --check ]]; then
    node shaders/check-post.mjs
else
    for pass in scene post post_vulkan; do
        "${HIRSEL:-hirsel}" build ui_host_web --gpu "$pass.gpu.json" -o "$tmp/$pass.json"
    done
    node shaders/check-post.mjs "$tmp/post_vulkan.json"
fi

if [[ $mode != --hirsel ]]; then
    for stage in vert frag; do
        src="shaders/uber.$stage"
        dst="$tmp/uber.$stage.spv"
        if command -v glslc >/dev/null 2>&1; then
            glslc --target-env=vulkan1.3 -O "$src" -o "$dst"
        elif command -v glslangValidator >/dev/null 2>&1; then
            glslangValidator -V --target-env vulkan1.3 "$src" -o "$dst"
        elif command -v naga >/dev/null 2>&1; then
            naga --keep-coordinate-space --input-kind glsl --shader-stage "$stage" "$src" "$dst"
        else
            echo "error: install glslc, glslangValidator, or naga-cli to compile SPIR-V" >&2
            exit 1
        fi
        spirv-val --target-env vulkan1.3 "$dst"
    done
    if [[ $mode == build ]]; then
        mv "$tmp"/uber.*.spv shaders/
    fi
fi
if [[ $mode != --check ]]; then
    mv "$tmp/post_vulkan.json" shaders/post.vulkan.json
    mv "$tmp"/{scene,post}.json ui_host_web/web/shaders/
fi
