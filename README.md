# hirsel-ui

A custom-rendered UI framework written in [Hirsel](https://hirsel.ai) for Linux (Wayland + Vulkan 1.3), macOS (AppKit + Metal) and the web (WebAssembly + WebGPU or WebGL2).

![Hirsel Studio, the workbench example, rendered by hirsel-ui](docs/workbench.png)

Views are pure Hirsel values. One engine lays them out, handles input and accessibility, and produces the same draw stream on every platform. A thin host per platform supplies the window, events and GPU.

## Packages

| Package | What it does |
| --- | --- |
| `ui_core` | View tree, layout, input, animation, accessibility and scene building |
| `ui_text` | Fonts, shaping, rich text and glyph outlines |
| `ui_edit` | Text editing engine behind the fields and the rich text editor |
| `ui_widgets` | Themes, controls, menus, tables, trees, virtual lists, Markdown, charts and the app shell |
| `ui_test` | CPU reference renderer, image diffs and semantic UI queries for tests |
| `ui_host_linux`, `ui_host_darwin`, `ui_host_web` | Platform hosts |
| `ui_apple_darwin`, `ui_login_darwin` | Optional [Apple services](docs/macos-apple-services.md), [device access](docs/macos-device-services.md) and [browser sign-in](docs/macos-plugins.md#authentication) |

## Run the workbench

Hirsel Studio shows every widget family and inspects its own UI. Build it from the repository root. You need a Hirsel toolchain that reads `.hdata` config files, which is newer than `0.5.2-pre` ([which one](docs/using-the-packages.md#which-compiler-to-use)).

```bash
mkdir -p target out

# macOS on Apple Silicon
hirsel build examples/workbench_darwin -o target/workbench_darwin
./target/workbench_darwin

# Linux: opens a window, or writes PNGs to out/ when there is no compositor
hirsel build --release -o out/workbench examples/workbench
./out/workbench

# Web: writes a static site to examples/workbench_web/dist
./examples/workbench_web/build.sh
```

Serve `dist/` with [`serve`](https://github.com/hirsel-lang/testing/tree/main/tools/serve), then open `http://127.0.0.1:8787/`.

## More examples

| Example | What it shows |
| --- | --- |
| [`chat_app`](examples/chat_app) | A coding assistant window and an endless message history, on all three platforms ([benchmark](docs/chat-benchmark.md)) |
| [`desktop_darwin`](examples/desktop_darwin) | Hirsel Notes: a multi-window macOS document app |
| [`atlas_darwin`](examples/atlas_darwin), [`native_darwin`](examples/native_darwin) | Maps, PDFs, web views and video beside Hirsel controls |
| [`card_field_app`](examples/card_field_app) | A zoomable canvas of cards drawn in one shader, with [shared state](examples/card_field_store) between viewers |
| [`bench`](examples/bench) | Layout, scrolling, text and animation benchmarks ([how they are measured](docs/ui-benchmark.md)) |

## Create a macOS app

Pyra creates, builds and signs macOS app bundles:

```bash
./tools/pyra/install.sh
pyra create my_app --platform macos
cd my_app
pyra run
```

## Test

```bash
hirsel test --workspace . --all   # every package
tools/ci/macos.sh                 # macOS host, bundles and reference images
```

After changing native code or shaders, rebuild with `ui_host_linux/native/build.sh`, `ui_host_darwin/native/build.sh` or `shaders/build.sh`.

## Documentation

- [Using the packages](docs/using-the-packages.md): add them to your app, the web frame limit and which compiler to use
- [Build a macOS app](docs/macos-apps.md), then the [window and event APIs](docs/macos.md), [plugins](docs/macos-plugins.md) and [verification](docs/macos-verification.md)
- [Interaction lab](docs/interaction-lab.md): capture and replay slow frames
- [Host protocol](hosts/PROTOCOL.md): how hosts talk to the engine
