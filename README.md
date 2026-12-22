# hirsel-ui

Cross-platform, custom-rendered UI framework written in Hirsel for Linux (Wayland + Vulkan 1.3), macOS (AppKit + Metal) and the web (WebAssembly + WebGPU or WebGL2).

![Hirsel Studio workbench rendered by hirsel-ui](docs/workbench.png)

## Architecture

Every platform shares the same pure-Hirsel UI engine (`authority: []`), flat 128-byte (`32 x u32`) uber-quad instance stream, and Windfoil quadratic Bezier outline store. The native hosts sit behind thin `FFI-3`/`FFI-5`/`FFI-7` C shims split across `thread: Initial` (windowing and events) and `thread: Any` (GPU submission and cross-thread wakeups). The web host has no FFI: the app is a Wasm module that takes typed events and returns the instance stream as bytes, and a JavaScript shim draws it.

## Packages

- **`ui_text`** (pure Hirsel, `authority: []`): TrueType/SFNT parser (`head`, `hhea`, `maxp`, `hmtx`, `cmap` 4/12, `loca`, `glyf` simple + compound), OpenType shaping (`GSUB`, `GPOS`, `GDEF` and `kern`, with Arabic joining, mark placement, and Indic and Universal Shaping Engine syllables), bidirectional text, font fallback chains, Windfoil 8-band quadratic Bezier outline store (`Rgba32Uint` texels), built-in resolution-independent vector icons, single-paragraph `layout_rich_text` styled spans with underline runs, word wrapping, `TextEdit` buffer (word jumps, undo, clipboard), and IME composition state machine.
- **`ui_core`** (pure Hirsel, `authority: []`): Xilem-style pure `Element[Msg]` value trees (`BoxNode`, `TextNode`, `RichTextNode`, `TextInputNode`, `ImageNode`, `IconNode`, `ScrollNode`, `OverlayNode`, `FocusableNode`, and regions kept by `ui_core.reuse` while their exact input is the same), SoA `RetainedTree` arena (`OWN-9` split fields + `std.bitset.BitSet` dirty masks), 2-phase cooperative layout (Flexbox, `FlexWrap`, equal-column `GridCols`, 4-slot `MeasureCache`, measured again and compared in tests (`root_checked`), physical-pixel snapping), `ImageStore` with RFC 1950/1951 PNG decoding via `std.flate`, an accessibility tree (`ui_core.a11y`: 41 roles with checked, selected, expanded, pressed, range, level and position state, set by views with the `Sem*` style ops and `vnode.named`, mirrored as NSAccessibility elements on macOS and as an ARIA DOM tree on the web, and served over AT-SPI on Linux), deterministic `SpringState` animation loop, `ui_core.fps` frame-rate meter overlay (`Ctrl+F` / `Cmd+F`), two-tier `Hitbox` hit-testing, automatic `CursorStyle` (`SigSetCursor`) resolution, pointer-capture `Draggable` (`SigPointerDrag` / `SigPointerDragEnd`) gestures, focus-path `Keymap` bubbling, opaque interior/edge splitting, 3-fragment paint caching, frosted-glass `KIND_BACKDROP_BLUR`, and offscreen `KIND_LAYER`/`KIND_LAYER_END` group opacity.
- **`ui_widgets`** (pure Hirsel, `authority: []`): Dark and light `Theme` design tokens; O(visible) `virtual_list` (10,000+ rows in constant arena size); a UTF-8 multi-line `TextArea` with selection, clipboard, undo and word movement; `list_nav` keyboard movement and type-ahead; a `toast` stack with enter and exit motion; auto-hiding `scrollbar`; `split` panes (drag, keys, collapse, double-click reset); `reorder` and `sortable` lists moved by pointer or keyboard; a `tree` with filtering and range selection; a `menu` with nested submenus (dropdown or at a point), `select` and `combobox`; `tooltip` with delays, `popover` and hover card; `tabs`, radio group and segmented control (`choice`); `number_field`, `date_picker`, `time_field` and `color_picker`; a variable-height virtual list (`vrows`) with section headers that hold at the top, a `table` with resizable, sortable columns and a command palette (`palette_cmd`); a three-colour theme `palette`, a `diff` view and image `zoom`; and the controls `slider`, `checkbox`, `toggle_switch`, `modal_dialog`, `icon_button`, `progress_bar`, `badge` and dividers. Ported from Rune: Markdown drawn natively (`md_view`, with streaming, find and selection across blocks), `text_input` fields and the rich-text area on the `ui_edit` engine, line and bar charts (`chart`), progress `indicators`, `card`s, `rolling` text, and the app shell (`shell_page` with its `shell_sidebar`, `shell_toolbar`, `shell_titlebar` and resizable `shell_pane`s).
- **System notifications** (`ui_core.notify`, ported from Rune's `rune-notify`): an app posts a notification with a title, body, buttons and info pairs through the render root, and gets the click back as a signal with an activation token that brings its window forward. Linux speaks D-Bus itself (`org.freedesktop.Notifications`, or the portal in a Flatpak sandbox), macOS uses `UNUserNotificationCenter`, the web the browser's `Notification`. See `hosts/PROTOCOL.md`.
- **`ui_test`** (pure Hirsel, `authority: []`): Scalar CPU reference rasterizer over the exact `Instance` + `OutlineStore` + `ImageStore` buffers (including separable `KIND_BACKDROP_BLUR` and `KIND_LAYER` compositing), per-pixel `owners` provenance, RGBA8 PNG encoder, visual `diff_heatmap`, semantic `TestHarness` queries (`find_by_role`, `find_by_label`, `click_label`, `click_role`), virtual clock support, and `motion_gate` snap checks.
- **`ui_host_linux`** (`FFI-3`/`FFI-5`/`FFI-7`): Wayland (`wl_compositor`, `wl_subcompositor`, `xdg_wm_base`, `wp_fractional_scale_manager_v1`, `wl_data_device` clipboard, `zwp_text_input_v3` IME, `wp_cursor_shape_v1`, `zxdg_decoration_manager_v1`) + XKB (key repeat, multi-click, edge resize and move for app-drawn title bars) + `eventfd` on `thread: Initial`, paired with multi-pass Vulkan 1.3 dynamic rendering (real GPU `BackdropBlur` + `KIND_LAYER` offscreen targets, live swapchain, and headless `render_offscreen_rgba` readback) + `eventfd` `wake_pump` on `thread: Any`. Colour scheme, contrast, accent and reduced motion come from the XDG Settings portal (`host.system_settings`), and the root follows reduced motion by itself.
- **`ui_host_darwin`** pairs AppKit and `CADisplayLink` on the initial thread with Metal on the Any lane. [Write a macOS app](docs/macos-apps.md) with Hirsel controls, editors, tables, outlines and panes. The [desktop host](docs/macos.md) supplies windows, menus, pasteboard, drops and system settings. Use [specialized views](ui_widgets/media.hirsel) for MapKit, PDFKit, Quick Look, WebKit and AVKit. See the [Flutter comparison](docs/macos-parity.md) and [plugin guide](docs/macos-plugins.md) for coverage and limits.
- **`ui_host_web`** (pure Hirsel, no FFI): the event and frame types a Wasm build exchanges with the browser (`protocol.hirsel`: pointer, wheel, key, paste and IME events in; instances, outlines and the accessibility tree out), and the browser side (`web/host.js`, with WebGPU and WebGL2 renderers and their WGSL shaders, `web/presenter.js`, which holds the whole scene from the changed instances each frame sends and gives it to a new renderer when the browser takes the device away, `web/outcome.js`, which says why a step failed, `web/a11y_dom.js`, the ARIA mirror of the accessibility tree, and `web/notify.js`, system notifications through the browser's `Notification`).
- **[Pyra](docs/macos-apps.md)** builds and signs macOS app bundles. The Hirsel executable reads `pyra.toml`, runs the compiler and assembles the app. A pinned Python companion provides `create`, `sync`, `doctor`, `preview` and `distribute`. Install with `./tools/pyra/install.sh` and reinstall after compiler or macOS updates. The default destination is `~/.local/bin`.
- **`examples/workbench_app`**: Hirsel Studio, the host-independent app (`app.hirsel`): its view, messages and state, and the one `on_signal` function every host hands the root's signals to.
- **`examples/workbench`**, **`examples/workbench_darwin`** & **`examples/workbench_web`**: the hosts' entry points for it on Linux (Wayland + Vulkan, or headless 2x HiDPI PNG output when there is no compositor), macOS (AppKit + Metal) and the browser (`./examples/workbench_web/build.sh` builds `dist/`; the shared static server below serves it on port 8787).
  The workbench inspects its own UI. Its window is the `shell_page` shell: a sidebar that lists the pages by category of widget (Studio, Inputs, Selection and menus, Overlays and feedback, Containers, Data, Views, Content, Charts, Shell), one page per widget family. Sections fold, a filter field finds a page by its title or by a widget on it (Enter opens the first match), and the list is one tab stop with arrow keys and type-ahead. The sidebar resizes by its edge, closes with the toolbar button or Ctrl+Shift+B (Shift+Cmd+B on macOS) and peeks back in from the window's left edge. The toolbar is the window's title bar and names the open page's category and title. The Studio pages are Overview (an editable code panel and a 10,000-row virtual list), Scene tree, Pass metrics (counters, a frame-time chart, a table) and the [Interaction lab](docs/interaction-lab.md). The others show one family each, from Number field and Date picker through Table, Tree, Diff, Markdown, Rich text editor and the charts to the App shell. Light and dark themes, spring animations, a draggable divider, a frosted Run Suite dialog, and a layout that follows the window. On macOS it draws on demand and sleeps when idle.
  The pages come from one table in `examples/workbench_app/nav.hirsel`; the comment at the top of `app.hirsel` says how to add one.
- **`examples/demo_linux`** & **`examples/demo_darwin`**: Native counter demos on Linux and macOS.
- **[Hirsel Notes](examples/desktop_darwin/main.hirsel)** pairs a [portable editor and desktop layout](examples/notes_app/notes.hirsel) with independent macOS windows, Settings, menu commands, Open and Save As panels, close confirmation and optional restoration of recent documents. It needs no writable directory grant.
- **`examples/notify_linux`**: a notification from a program with no window: `notify <title> [body] [button]...` posts it and prints the click.
- **`examples/a11y_linux`**: a small view served over AT-SPI from a program with no window: `a11y <session bus socket> <milliseconds>`.
- **`examples/gpu_diff`**: Differential Vulkan-vs-CPU golden test harness rendering every scene primitive (including `BackdropBlur` and `KIND_LAYER`), and edges between device pixels at four window scales, through both `ui_test.raster` and `ui_host_linux.host.render_offscreen_rgba`, emitting visual diff heatmaps.
- **[Hirsel Atlas](examples/atlas_darwin/main.hirsel)** uses a Hirsel toolbar to control a MapKit map, PDFKit viewer and Quick Look preview. Displaying a map requires no access to the device’s location.
- **[Hirsel Preview](examples/native_darwin/preview.hirsel)** combines a Hirsel photo viewer and controls with a WebKit guide, movie player and map. Try opening, remembering, copying and printing a photo or requesting device verification.
- **`ui_apple_darwin`** supplies optional [Photos, StoreKit 2, Keychain and Google Sign-In](docs/macos-apple-services.md) integrations and [device services](docs/macos-device-services.md) including camera, microphone, audio, screen recording, location, Bluetooth, contacts, calendar, Spotlight, iCloud and global shortcuts. Each has a separate grant.
- **`ui_login_darwin`** adds an optional [system browser authorization flow](docs/macos-plugins.md#authentication) with PKCE and a registered callback.
- **`examples/gpu_diff_darwin`**: The same scenes (`examples/gpu_scene`) through Metal: `ui_host_darwin.host.render_offscreen_rgba` renders offscreen and reads the pixels back for comparison with `ui_test.raster`. `hirsel build examples/gpu_diff_darwin -o target/gpu_diff_darwin && ./target/gpu_diff_darwin` writes `out/gpu_diff*_{cpu,gpu,heatmap}.png` and `out/gpu_diff*_status.txt`, and fails below 99% pixel parity in the golden scene or when any pixel of the edge scenes differs.
- **`examples/grid_linux`**: The control grid of `examples/bench` in a window, with [every frame of a run recorded](docs/interaction-lab.md#record-a-whole-run).
- **`examples/bench`**: Cross-platform pure-Hirsel stress benchmark suite measuring 576 cells of real controls, a tree with its large part kept, 10,000-row `virtual_list` scrolling, 1,000-glyph `RichText` shaping, scene building, and 120 Hz spring stepping.

## Use it in your app

Add the host you need from Git. It brings the rest of the UI with it:

```bash
hirsel add github:hirsel-lang/ui/ui_host_linux@COMMIT --allow Clock,Foreign  # Linux
hirsel add github:hirsel-lang/ui/ui_host_web@COMMIT                          # web
hirsel add github:hirsel-lang/ui/ui_host_darwin@COMMIT --allow Foreign       # macOS
```

Source can name only what its own package binds, so also bind each UI package your code mentions. The host's archive already holds them: take the package's root from the new `hirsel.lock` and add it with `hirsel add sha256:ROOT --as ui_core`. Bind them all before you write code that uses them, because `add` checks the package first. The manifest then has one fetch and any number of these:

```hirsel
("ui_host_linux", Published(
    package: "hirsel.ai/ui_host_linux",
    major: 0,
    root: "sha256:...",
    locator: Git(url: "https://github.com/hirsel-lang/ui", rev: "COMMIT", dir: Some("ui_host_linux")),
    authority: [Clock, Foreign],
)),
("ui_core", Published(package: "hirsel.ai/ui_core", major: 0, root: "sha256:...", locator: Store, authority: [])),
```

- **Linux**: grant `Foreign("hirsel.ai/ui_host_linux@0/host/LinuxWin")` and `Foreign("hirsel.ai/ui_host_linux@0/host/LinuxGpu")`. Pass empty lists for the shaders of `open_window` to use the ones built into the host.
- **Web**: `hirsel assets export . --from ui_host_web --output dist/ui` writes the page runtime to `dist/ui/ui_host_web/web`, with `host.js` and the shaders in it. Set `compute.wire_bytes`, below.
- **macOS**: grant `Foreign("hirsel.ai/ui_host_darwin@0/host/DarwinWin")` and `Foreign("hirsel.ai/ui_host_darwin@0/host/DarwinGpu")`.

### The web frame limit

`wire_bytes` under `compute` in a web app's `hirsel.hdata` is the most bytes one frame may take, and Hirsel's default of 1 MiB is small for a full window. The first frame is the largest, because it carries every shape (128 bytes each), the outlines of every glyph on show, the pixels of every picture (4 bytes each) and the accessibility tree. Later frames carry changes. The first frames of the web examples:

| Example | 1180 x 820 | 3840 x 2160 |
| --- | --- | --- |
| `card_field_web` | 72 KB, 70 shapes | 72 KB, 70 shapes |
| `chat_web`, infinite history | 179 KB, 612 shapes | 457 KB, 2,673 shapes |
| `chat_web` | 367 KB, 1,243 shapes | 545 KB, 2,029 shapes |
| `workbench_web` | 463 KB, 1,599 shapes | 463 KB, 1,599 shapes |

They set `wire_bytes: 4194304`, over seven times the largest. Allow more for large pictures or fonts with many glyphs: a 1024 x 1024 picture alone is 4 MiB. `memory_pages` (64 KiB each) has to hold a frame as well. A frame over the limit stops the page with its size, the limit and the setting to raise.

### Boxes that let the pointer through

A box takes the pointer over its whole area even when it paints nothing. `NoPointerSelf` leaves the pointer to the box's children, so a press, hover or wheel beside them reaches what is underneath, like `pointer-events: none` on a parent with `auto` on its children. It covers one box, so give it to each unpainted box in a nest. `NoPointer` turns off the box and everything in it.

## Chat examples

Two apps in `examples/chat_app`, written once and shown by three hosts. They replicate the examples of [gpuix](https://github.com/remorses/gpuix/tree/main/examples) (Apache-2.0): the same windows, content and behaviour, rebuilt on this toolkit's widgets.

- **chat** (`chat.hirsel`): a coding assistant's window. A sidebar of threads that collapses, a transcript of turns (Markdown, highlighted code, patches, folded work logs) in a measured virtual list that stays at the newest turn, a composer with model, effort and access pickers, and an inspector panel.
- **infinite** (`infinite.hirsel`): a history of any length kept one window of pages at a time. Scrolling near an edge asks for the next page, which arrives a moment later without moving what is on screen; a link in a message opens the page around another message.

Each host takes the app and the number of turns:

```bash
# Linux: a Wayland + Vulkan window, or PNGs in out/ when there is no compositor
hirsel build --release -o out/chat examples/chat
./out/chat                      # the chat window
./out/chat infinite 1000        # the infinite history, 1,000 messages
./out/chat chat 1000            # the chat window with a 1,000-turn thread

# macOS: AppKit + Metal, the traffic lights inside the chat's own top strip
hirsel build examples/chat_darwin -o target/chat_darwin
./target/chat_darwin infinite 1000

# Browser: WebGPU or WebGL2
./examples/chat_web/build.sh
(cd examples/chat_web/dist && serve)  # then open http://127.0.0.1:8787/?app=infinite&turns=1000
```

Without a compositor the Linux host writes `chat_main.png`, `chat_picker_open.png`, `chat_sidebar_collapsed.png` and `chat_1000_turns_scrolled.png`, or for the infinite history `infinite_main.png`, `infinite_loading_older.png` and `infinite_after_jump.png`.

## Shaders and host protocol

- `shaders/uber.vert`, `shaders/uber.frag`, `shaders/post.vert`, `shaders/post.frag` (plus compiled `.spv` binaries): Vulkan 1.3 GLSL 450 uber-quad and multi-pass blur/layer post-process shaders (`./shaders/build.sh` compiles via `naga`).
- `shaders/uber.metal`: Metal early-Z opaque pre-pass, alpha pass, SDF shapes, image sampler, Windfoil band evaluator, and `vs_post`/`fs_post` multi-pass blur/layer shaders.
- `hosts/PROTOCOL.md`: Two-module `Initial`/`Any` `FFI-7` split and 8-word scalar event ring specification.

## Interaction lab

Press **⌥⇧⌘T** in Studio on macOS, or **Ctrl+Alt+Shift+T** elsewhere, to
capture the last five seconds. **⌃⇧⌘T** or **Ctrl+Alt+Shift+H** retrieves the
most recent hitch over 50 ms. Open **Interaction lab** in the sidebar to review
and copy the trace. The Studio web status bar opens a local viewer for
comparing replays, inspecting dispatch and GPU timings, and exporting Perfetto traces. See the [iteration guide](docs/interaction-lab.md).

## Benchmarks

Measured with `hirsel build --release -o out/bench examples/bench && ./out/bench` on Linux x86_64 with the direct compiler, on a host shared with other builds:

| Workload | Result |
| --- | --- |
| 1,200-node grid incremental update (grid kept) | 0.01 ms/frame (8 ms initial build) |
| 10,000-row `virtual_list` (120-frame scroll sweep) | 0.23 ms/frame, 48 peak live arena nodes |
| `RichText` shaping + wrapping (1,040 glyphs) | 0.20 ms |
| Scene of 2,000 instances | 0.56 ms new, 0.25 ms filled again |
| 50 concurrent springs x 240 frames at 120 Hz | 0.53 ms total (2.2 us/frame) |
| 100,000 rows of differing height | 7 ms to make, 5 us for 100 in and out at the top, under 1 us for one row or a new width |
| Semantics of 1,200 buttons | 0.7 ms to build, 0.01 ms after a scroll, 0.04 ms after one changed |
| 576 cells of real controls, median frame: the pointer moves, one value changes, every control changes | 0.05, 0.6 and 4.0 ms with six kinds of control; 0.08, 0.3 and 12.8 ms with twelve others |

[Record a whole run](docs/interaction-lab.md#record-a-whole-run) shows the last workload in a window.

## Commands

Every package here needs Hirsel 0.6.0, whose toolchain is written in Hirsel and which has no release yet. Hirsel 0.5.2-pre refuses them. Until 0.6.0 is out, use the compiler seed CI pins, [bootstrap-53d77cb7](https://github.com/hirsel-lang/hirsel/releases/tag/bootstrap-53d77cb7). Unpack it, put its directory first on `PATH` and export `HIRSEL="$(command -v hirsel)"` for the build scripts. What was seen to work with it, on 2026-12-22:

| Target | State |
| --- | --- |
| Linux x86-64 | Checks, the native archives, release builds, windows, the GPU work and all tests, except those of `examples/card_field_store`: its `assets` 1.3.1 needs a compiler built from Hirsel main at `e2184fd97d` or later. |
| Web | `hirsel sdk ts` refuses packages with Compute exports ("standalone hirsel does not build yet"), and all three web examples have them. A compiler built from Hirsel main at `e09c93aa9e` builds all three, and they run in Chrome with WebGPU and with WebGL2. A `build.sh` that stops leaves the last `dist/` in place. |
| macOS | The scroll tests of `ui_core` pass, and nothing else was tried. No app links: `hirsel build` refuses every archive that declares an Apple system library ("which is not a Linux system library"). A compiler built from Hirsel main at `6f05002f66` builds the apps and passes the tests on a macOS 27.3 virtual machine, but cannot install [Pyra](docs/macos-apps.md) or build the Swift services ([what was checked](docs/macos-verification.md)). |

Run a package's deterministic tests (cached on repeat runs). A `--workspace` run stops at the first package without an archive for your system, so CI goes through the packages one at a time:

```bash
hirsel test ui_core --all
```

Compile SPIR-V shaders (requires `naga-cli` or `glslc`):

```bash
./shaders/build.sh
```

Rebuild and verify the Linux FFI-3 native archives and run the Linux workbench (opens a Wayland + Vulkan window when available, or writes `out/workbench.png`, one `out/workbench_<page>.png` per page, six pages again in the light theme and three shots of a small window, headlessly):

```bash
./ui_host_linux/native/build.sh
hirsel check ui_host_linux
hirsel build --release -o out/workbench examples/workbench
./out/workbench
```

For installed TrueType faces and colour emoji on macOS, grant `Foreign("hirsel.ai/ui_host_darwin@0/host/DarwinText")`.
Use `ui_host_darwin.host.register_font(text_cap, mut root.fonts, "Menlo-Regular")` for a named face
or `register_ui_fonts` for regular, bold, italic and monospaced faces. Neither requires a directory grant.
Call `ui_text.text.enable_emoji(mut root.fonts)` before laying out text.
Use `ui_host_darwin.host.present_root_with_emoji(mut win, text_cap, mut root, bg)`
to draw a window. A headless client can call `ui_host_darwin.host.redraw_with_emoji(text_cap, mut root)`
before CPU rasterization. The text capability works independently of the window and GPU.
Each cluster keeps its original UTF-8 byte offsets and shares a cached image across text styles.

On Apple Silicon, [create a macOS app](docs/macos-apps.md) with a Hirsel UI and a map. Drop `--features maps` for a starter with no specialized views.

```bash
./tools/pyra/install.sh
pyra create my_app --platform macos --features maps
cd my_app
pyra doctor
pyra run
```

The repository includes the [native archives and macOS checks](docs/macos-verification.md). From the repository root, use the commands below to rebuild or test individual components.

```bash
./ui_host_darwin/native/build.sh
./ui_host_darwin/native/test-desktop.sh # Hidden AppKit windows, private pasteboard and temporary files
./ui_host_darwin/native/test-text.sh     # Checks colour emoji without opening a window
./ui_host_darwin/native/test-services.sh # Embedded views and isolated bundle data
./ui_login_darwin/native/test-login.sh   # Intercepts the browser session
./ui_apple_darwin/tests/test-services.sh # Swift host and disposable app
./tools/pyra/test-bindings.sh            # Generated C and Hirsel plugin bindings
./tools/pyra/test-macos.sh               # Signed bundle and entitlements
./ui_host_darwin/native/test-pointer.sh  # Opens a temporary window and panel
hirsel check ui_host_darwin
hirsel build examples/desktop_darwin -o target/desktop_darwin
./target/desktop_darwin --smoke          # Draw and resize two hidden windows
./target/desktop_darwin                  # Interactive Hirsel Notes
./tools/pyra/macos-host build examples/native_darwin -o target/native_darwin
./target/native_darwin --smoke           # Hirsel controls and specialized OS views
hirsel build examples/demo_darwin -o target/demo_darwin
./target/demo_darwin
hirsel build examples/workbench_darwin -o target/workbench_darwin
./target/workbench_darwin
./tools/pyra/install.sh                 # once: installs the `pyra` command
pyra run examples/workbench_darwin      # System notifications need a bundle
pyra run examples/native_darwin         # Interactive Hirsel Preview
pyra run examples/atlas_darwin          # MapKit, PDFKit and Quick Look
pyra run examples/desktop_darwin        # Notes with a stable preferences domain
hirsel build --release examples/card_field_darwin -o target/card_field_darwin
./target/card_field_darwin
```

`examples/card_field_app` is an endless canvas of control cards (a switch, a vertical slider and its value in three digits on each), with a macOS entry point (`examples/card_field_darwin`, above) and a browser one (`examples/card_field_web`). Scroll to zoom from about ten cards to hundreds of thousands, drag to pan, click to start a wave of colour. The cards are a single `ui_core.scene.CardField` instance (`KIND_CARD_FIELD`): the shader works out every card's state from its cell and the time for each pixel, so a frame costs the same at every zoom. The Metal, WebGPU and WebGL2 renderers draw this kind; the Vulkan shaders and the `ui_test` CPU reference skip it.

```bash
./examples/card_field_web/build.sh          # needs `sdk ts` for Compute exports, see Commands
(cd examples/card_field_web/dist && serve 8788)  # add ?renderer=webgl2 for the fallback
```

Every viewer of the card field can share one view. `examples/card_field_store` is a small store written in Hirsel on `std` alone: it holds the shared state (the camera, the waves in flight and when the clock started), keeps it in `out/card_field.state`, serves the browser build, and takes WebSocket viewers on the same port. A viewer sends it operations (pan, zoom, start a wave); the store puts them in order and sends each to everyone, and every viewer applies it with the same function (`examples/card_field_app/sync.hirsel`), so all hold the same state to the bit. A viewer shows its own input at once and replays it over the store's order as that arrives. The cards need no syncing: each is a function of its cell and the shared clock. The macOS window and the page each join the store when it is running and run by themselves when it is not.

```bash
./examples/card_field_web/build.sh
hirsel build --release examples/card_field_store -o target/card_field_store
mkdir -p out && ./target/card_field_store   # serves http://127.0.0.1:8790/ and ws://127.0.0.1:8790/hirsel
./target/card_field_darwin                  # joins the store; open the page in as many tabs as you like
```

The one part not in Hirsel is the page's socket: a Wasm module cannot open one, so about forty lines of JavaScript in `examples/card_field_web/index.html` carry bytes between the module and the store without reading them. The store listens on loopback only and takes anyone who connects.

## Platform bring-up

- **Linux**: Tested on x86_64 Linux with Clang + `naga-cli`. Live presentation uses a Wayland compositor and a Vulkan 1.3 ICD (such as Mesa RADV, ANV, or lavapipe).
- **macOS**: Tested on Apple Silicon with Xcode Command Line Tools (`./ui_host_darwin/native/build.sh`).
- **Web**: `./examples/workbench_web/build.sh`, then `serve` from `examples/workbench_web/dist` and open `http://127.0.0.1:8787/` in a browser with WebGPU or WebGL2. `serve` is the shared static server in [hirsel-lang/testing](https://github.com/hirsel-lang/testing) `tools/serve`, built there once with `hirsel build . --frozen --grant ReadOnlyDir=. --grant 'Net=Listen 127.0.0.1/32 0-65535' --grant Tasks --grant Stderr --grant Clock --grant Stdout -o serve`. It serves its working directory on loopback (port 8787, or the port given) with the Wasm, module, WGSL and font types the examples need.
