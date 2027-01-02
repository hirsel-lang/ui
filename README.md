# hirsel-ui

A custom-rendered UI framework written in [Hirsel](https://hirsel.ai) for Linux (Wayland + Vulkan 1.1), macOS (AppKit + Metal) and the web (WebAssembly + WebGPU or WebGL2).

![Hirsel Studio, the workbench example, rendered by hirsel-ui](docs/workbench.png)

Views are pure Hirsel values. One engine lays them out, handles input and accessibility, and produces the same draw stream on every platform. A thin host per platform supplies the window, events and GPU.

## Packages

| Package | What it does |
| --- | --- |
| `ui_core` | View tree, layout, input, animation, accessibility and scene building |
| `ui_text` | Fonts, shaping, rich text and glyph outlines |
| `ui_edit` | Text editing engine behind the fields and the rich text editor |
| `ui_widgets` | Themes, controls, menus, tables, trees, virtual lists, Markdown, charts and the app shell |
| `spatial_rtree` | Nearest points and points within a radius, in 2D or 3D, without measuring them all |
| `ui_qr` | Optional: shows a [`hirsel.ai/qr`](https://github.com/hirsel-lang/codecs/tree/main/qr) code, sharp at every display scale |
| `ui_test` | CPU reference renderer, image diffs and semantic UI queries for tests |
| `ui_host_linux`, `ui_host_darwin`, `ui_host_windows`, `ui_host_web` | Platform hosts |
| `ui_apple_darwin`, `ui_login_darwin` | Optional [Apple services](docs/macos-apple-services.md), [device access](docs/macos-device-services.md) and [browser sign-in](docs/macos-plugins.md#authentication) |

## Flexible layout

Rows and columns place children in source order. `Gap(8.0)` separates adjacent items and lines. `GapXY(x: 8.0, y: 12.0)` sets horizontal and vertical spacing separately. `Wrap` starts a new line when the next item and its gap would exceed the available length. Each line distributes its own space. Stretch affects only automatic cross sizes.

Use `WGrow` and `HGrow` to share remaining space by weight above each minimum. Use `FlexGrow` for growth from a preferred size along the parent’s direction. Its starting size is the item’s main size or content. `FlexBasis` overrides that size in points and `FlexBasisPct` takes a fraction of a definite length (0.5 means half). A total `FlexGrow` below one leaves some room unused. `Shrink` opts into giving up space by weight times starting size, except along a scrolling axis. Minimum and maximum sizes constrain the result.

For example, two items with `[FlexBasis(50.0), FlexGrow(1.0)]` and `[FlexBasis(0.0), FlexGrow(1.0)]` in a row of width 108 with an 8 point gap receive 75 and 25 points. See the [fixture coverage](docs/flex-fixtures.md) for the subset shared with Yoga.

## Run the workbench

Hirsel Studio shows every widget family and inspects its own UI. Build it from the repository root. You need a Hirsel toolchain that reads `.hdata` config files, which is newer than `0.5.2-pre` ([which one](docs/using-the-packages.md#which-compiler-to-use)).

```bash
mkdir -p target out

# macOS on Apple Silicon
hirsel build examples/workbench_darwin -o target/workbench_darwin
./target/workbench_darwin

# Linux: opens a window, or writes PNGs to out/ when there is no compositor
hirsel build -o out/workbench examples/workbench
./out/workbench

# Web: writes a static site to examples/workbench_web/dist
./examples/workbench_web/build.sh
```

Use [Studio’s shader preview](ui_host_web/README.md#edit-a-running-page) to edit the WebGPU renderer live. To view the static app, serve `dist/` with [`serve`](https://github.com/hirsel-lang/testing/tree/main/tools/serve).

## More examples

| Example | What it shows |
| --- | --- |
| [`chat_app`](examples/chat_app) | A coding assistant window and an endless message history, on all three platforms ([benchmark](docs/chat-benchmark.md)) |
| [`desktop_darwin`](examples/desktop_darwin) | Hirsel Notes: a multi-window macOS document app |
| [`atlas_darwin`](examples/atlas_darwin), [`native_darwin`](examples/native_darwin) | Maps, PDFs, web views and video beside Hirsel controls |
| [`card_field_app`](examples/card_field_app) | A zoomable canvas of cards drawn in one shader, with [shared state](examples/card_field_store) between viewers |
| [`bench`](examples/bench) | Layout, scrolling, text and animation benchmarks ([how they are measured](docs/ui-benchmark.md)) |
| [`shared_writer_app`](examples/shared_writer_app) | Two writers, one durable Place, offline drafts and anchored reviews ([guide](docs/shared-writer.md)) |

## Create a macOS app

Pyra creates, builds and signs macOS app bundles:

```bash
./tools/pyra/install.sh
pyra create my_app --platform macos
cd my_app
pyra run
```

## Fills and masks

Use `BgLinear` for two to four colours along any direction. `ClipCurve` reveals one side of a cubic, and `CurveEdge` draws a fill, stroke or glow along it. A chart can use the same curve for both. See the [chart test](ui_test/tests.hirsel), [drawing rules and limits](docs/retained-interactions.md#fills-edges-and-clipping) and [renderer examples](examples/gpu_scene/brush.hirsel).

```hirsel
let cut = ui_core.brush.Curve(
    side: Below, u1: 0.3, u2: 0.7, v0: 0.5, v1: 0.9, v2: 0.1, v3: 0.5,
)
let wash = ui_core.brush.linear(0.0, 1.0, ui_core.geom.hex(0x44FFE2), ui_core.geom.transparent())
ui_core.vnode.box_v([W(240.0), H(80.0), BgLinear(wash), ClipCurve(cut)], [])
```

## Test

```bash
hirsel test --workspace . --all   # every package
tools/ci/macos.sh                 # macOS host, bundles and reference images
```

Run `shaders/build.sh` with a Hirsel compiler supporting `--emit vulkan` and `--emit metal`, Node 22 or newer and `spirv-val`. WebGPU, Vulkan and Metal share [scene](ui_host_web/web/shaders/scene.hirsel), [paint](ui_host_web/web/shaders/paint.hirsel) and [post-processing](ui_host_web/web/shaders/post.hirsel) code. The build checks source digests, bindings, parameter layouts, source maps and SPIR-V before replacing the packaged shaders. Use `shaders/build.sh --check` to validate the checked-in products without recompiling.

The [Vulkan 1.1 renderer](native/vulkan_renderer.h) owns the pipelines, render passes, uploads, frame recording and recovery. The [Linux adapter](ui_host_linux/native/linux_gpu.c) supplies the Wayland surface and the event loop wakeup. See [the window lifetime contract](hosts/PROTOCOL.md#vulkan-windows) to integrate another host.

The Linux window and offscreen hosts embed all eight modules. An app using the built-in shaders passes two empty byte lists to `open_window` or `open_offscreen` and needs no shader directory grant. The [Hirsel offscreen reference](ui_host_linux/vulkan/service.hirsel) uses the Vulkan 1.3 system interface for dynamic rendering and synchronization. It runs the same shaders in `gpu_diff` and `bench_gpu`. For a custom alpha shader pair, match the entries and layout in [the scene product](shaders/scene.vulkan.json). The UI, paint and full scene passes share its vertex stage. The paint pass handles effects and images without paying for the field of animated cards.

To package the same Vulkan shaders for another host, run `node shaders/vulkan.mjs out/shader_spv_embedded.h` with `spirv-val` on your path. It reads the five checked-in pairs, validates them for Vulkan 1.1 and shares the common vertex module. No Linux build or device is needed. The shader build and the Linux native build generate the Hirsel offscreen module from those same bytes.

The [Metal renderer](native/metal_renderer.h) embeds generated source for opaque shapes, translucent scenes, live frames and post-processing. Apps can supply a precompiled library for their platform to skip source compilation on launch. The [live frame fragment](ui_host_web/video.hirsel) reads up to eight BGRA or NV12 surfaces. The renderer retains both planes until completion and uses the ordinary image when no matching surface is available. The [macOS adapter](ui_host_darwin/native/darwin_gpu.c) owns AppKit resize tracking and window lookup. See [Metal surfaces](hosts/PROTOCOL.md#metal-surfaces) for the shared host contract.

After changing Linux native code or SPIR-V, run `ui_host_linux/native/build.sh` with Vulkan development headers, Node and `spirv-val` installed to update both hosts and archive pins. After changing Darwin native code or Metal shaders, run `ui_host_darwin/native/build.sh`. Rebuild on a Mac with the Metal toolchain to update the offline library as well as the embedded source.

The Vulkan and Metal builds print device compiler errors with the Hirsel expression and its callers. For example, an error in a rounded clip can point into `geometry.hirsel` and show the path from the post-processing entry. The build interprets `spirv-val` line numbers as instruction ordinals in the decoded module. Metal reports line and column in the generated `uber.metal`. Only the shader binaries go into the Vulkan archive.

Generated operations are labeled. If you edited the source during compilation, run `shaders/build.sh` again before rebuilding the archive. The build omits locations for changed files and unmapped code.

## Documentation

- [Using the packages](docs/using-the-packages.md): add them to your app, the web frame limit and which compiler to use
- [Build a macOS app](docs/macos-apps.md), then the [window and event APIs](docs/macos.md), [plugins](docs/macos-plugins.md) and [verification](docs/macos-verification.md)
- [Interaction lab](docs/interaction-lab.md): capture and replay slow frames
- [Host protocol](hosts/PROTOCOL.md): how hosts talk to the engine
