# WebGPU renderer

Edit [scene.hirsel](web/shaders/scene.hirsel) for translucent painting,
[opaque.hirsel](web/shaders/opaque.hirsel) for the depth pass or
[post.hirsel](web/shaders/post.hirsel) for group opacity and backdrop blur.
All three use [geometry.hirsel](web/shaders/geometry.hirsel) for clipping.
The opaque and scene passes share [quad.hirsel](web/shaders/quad.hirsel)
for vertex placement. Editing the scene or opaque fragment rebuilds only
the corresponding pipeline.
The [scene plan](scene.gpu.json) also imports the glyph, paint and card helpers.
Each plan links vertex and fragment stages into one `web` product.
The [native entries](scene_native.hirsel) place and clip the same quads on
Linux and macOS. Vulkan uses a shared vertex module for simple controls, general painting and
animated card fields. The [Linux post pass](post_vulkan.hirsel) adapts the compositor to
cropped textures. [Metal](scene_metal.hirsel) flips clip-space Y and
shares its scene vertex program with [live video](video.hirsel). Its post
pass uses `post.gpu.json --emit metal` directly.

Run `shaders/build.sh` at the repository root to regenerate three browser
assets, five Vulkan pairs and four Metal pairs. Each Vulkan pair uses
SPIR-V 1.3 and is validated for Vulkan 1.1. The Linux window renderer
uses Vulkan 1.1. The separate Hirsel offscreen reference uses 1.3. See the
[native build instructions](../README.md) to refresh embedded copies.

The renderer takes entry names, resource slots and parameter word offsets
from the compiler. It verifies the interface digest and every named host
input. The depth pass reads only the instance buffer. The translucent
pass can also read outlines and images. WebGL2 uses its own shaders.

## Optional D3D12 assets

Run the following from the repository root with Node 22 or newer, a
Hirsel compiler supporting `--emit d3d12` and
[Microsoft DXC v1.10.2611](https://github.com/microsoft/DirectXShaderCompiler/releases/tag/v1.10.2611).
Set `HIRSEL` and `DXC` to executable paths if needed. The builder checks
DXC version 1.10.2611.19. Use the matching archive and its included
libraries. Verify the archive before extraction.

| Archive | SHA-256 |
| --- | --- |
| `dxc_2026_11_26.zip` | `c3a3a2ae487b80907671eb2b141749a875fe316f50de228d1bf20eb96374f113` |
| `linux_dxc_2026_11_25.x86_x64.tar.gz` | `71ee050836a94a9086dd8dfae37c7aa82e7bec55743f4601c3c38d6fb648f005` |

```sh
node shaders/d3d12.mjs target/ui_d3d12.h
node shaders/check-d3d12.mjs
```

Only these commands use DXC. The builder links five Hirsel plans, compiles
eight distinct Shader Model 6.0 stages and generates five version 1.0 root
signatures. It checks DXIL bindings and block sizes against Hirsel reflection,
verifies both stages against each signature with DXC and replaces the header
only after all passes succeed. To use
previously linked products, append `--from DIR` to the build or `DIR` to
the test. The directory must contain `{scene,ui,paint,opaque,post}.d3d12.json`
from this source checkout. DXC errors retain the HLSL location and include
the Hirsel expression and callers when a current source map covers the error.

Include the generated header in one C or C++ translation unit. The program
objects `hirsel_ui_d3d12_scene`, `hirsel_ui_d3d12_ui`, `hirsel_ui_d3d12_paint`,
`hirsel_ui_d3d12_opaque` and `hirsel_ui_d3d12_post` each provide `vertex`
and `fragment` pointers. Pass the program's `root` and `root_size` to
`CreateRootSignature`. Use each stage's `dxil` and `size` for the pipeline
bytecode. Scene, UI and paint share the same vertex object.

Parameter indices are relative to the stage. Add zero to `parameter`
for a vertex block or field and add `vertex->parameter_count` for a
fragment block or field. Each stage also records its register `space`
and the `slot` of each binding for inspection.

* Use `SetGraphicsRoot32BitConstants` for each block with nonzero `words`.
  The `draw` words are the vertex and instance bases, in that order.
  In `constants`, word *i* corresponds to `fields[i]`. Write scalar
  values by name and leave resource words zero. Copy only `words` words.
  For example, `vs_scene` has seven fields but its last scalar is unused.
* Inspect all `field_count` fields for resources. For each nonzero `kind`,
  bind a single-descriptor table with `SetGraphicsRootDescriptorTable`.
  A `t` uses a raw buffer SRV for `ReadBuffer` or a 2D SRV for `Texture`.
  An `s` uses a sampler. The header carries the complete shader and binding
  data. Neither DXC nor Hirsel is needed on the device.

## Browser bundles

Pass the generated SDK module as `sdkModule` and import `digest` from the
same SDK's `artifact.js` as `wasmDigest`. The loader checks the Wasm bytes
before opening the machine. Serve `artifact.js`, `index.js`, `codec.js` and
`compute.wasm` together with the web assets listed in `hirsel.hdata`.

From the repository root, build and check the packaged examples with a
GPU-enabled Hirsel installation, Node 22 or newer and Chrome. The check
opens the actual apps with WebGPU and WebGL2 and samples their canvases.
Card Field runs disconnected. All requests stay inside Playwright.

```sh
npm ci --prefix tools/studio
for app in workbench_web chat_web card_field_web; do
  ./examples/"$app"/build.sh
done
node tools/studio/check-examples.mjs
```

## Canvas ownership

The host tries WebGPU before WebGL2. A canvas that already gave out a
WebGPU context cannot give out a WebGL2 context, even after a failed
configuration. If the original canvas cannot open WebGL2, the host tries
a copy with the same attributes and children. It swaps in the copy only
after the renderer opens. Use `app.presenter.canvas` after
`mountHirselApp` resolves to attach any page-specific event handlers.
The host binds input, sizing and context restoration to the selected canvas.

On device loss the presenter keeps applying changes to its copy of the scene.
It reopens WebGPU when the page is visible and redraws that scene immediately.
Closing the mount cancels outstanding retries.

## Edit a running page

From the repository root, use a Hirsel build with GPU edit profiles, Node
22 or newer and Chrome with WebGPU enabled. Set `HIRSEL` to an absolute
compiler path and `STUDIO_CHROME` to a Chromium executable if needed.

```sh
npm ci --prefix tools/studio
./examples/workbench_web/build.sh
node tools/studio/lab.mjs shaders
```

Studio opens a Workbench window and starts one `hirsel dev` process per
plan. Edit `ui_host_web/web/shaders/*.hirsel`. The terminal reports the
compiler and its phases, the stages that changed and the first frame that
used them. A shared helper waits for all affected products. Fixing an error
resumes the preview. Closing the window stops all watchers. Playwright serves
the built files inside that browser session without a listening port.

Add `--output /tmp/workbench.perfetto.json` and press **Ctrl+Alt+Shift+T**
after a save to [export the last five seconds with shader timings](../docs/interaction-lab.md#what-a-page-can-and-cannot-time).

To test the whole path on a disposable copy of the shader sources after
building the Workbench, run `node tools/studio/check-shaders.mjs`.
It defaults to SwiftShader. Set `STUDIO_WEBGPU=hardware` to require
a physical adapter. To keep the joined trace and time 21 real fragment
edits on the 1024×768 Workbench, use

```sh
STUDIO_TEST_TRACE=/tmp/workbench.perfetto.json GPU_WORKBENCH_ROUNDS=21 \
  node tools/studio/check-shaders.mjs
```

Each edit changes the shader, waits for a submission notice and checks
the color in a canvas screenshot. The command keeps raw samples and reports
median and p90. Save-to-notice includes delivery to the test process.
Save-to-capture includes taking, decoding and checking a screenshot.
Neither measurement establishes when a display showed the frame.

Add `GPU_WORKBENCH_UNDO=1` to alternate between two versions after
warming both. The check requires a compiler cache hit, a pipeline restore
and the right color on every measured edit. Omit it to time distinct saves.

### Manual reload

Open a separately served Workbench with `?shaders=dev`. Run each command
in its own terminal from the repository root while editing the source files.

```sh
hirsel dev ui_host_web --gpu scene.gpu.json -o examples/workbench_web/dist/web/shaders/scene.json --json
hirsel dev ui_host_web --gpu opaque.gpu.json -o examples/workbench_web/dist/web/shaders/opaque.json --json
hirsel dev ui_host_web --gpu post.gpu.json -o examples/workbench_web/dist/web/shaders/post.json --json
```

Press **Ctrl+Alt+Shift+P** after the affected products publish. The console
reports the first submission that draws with each new edition. An embedding
page can call `await app.reloadShaders()` on the handle from `mountHirselApp`.
To track exact builds, pass the published JSON events keyed by pass, such as
`await app.reloadShaders({ scene: sceneEvent, opaque: opaqueEvent, post: postEvent })`. A post-only
edit needs just `{ post: postEvent }`. The page verifies each event against
the downloaded bytes. A shared file must have identical bytes in every
plan that uses it. A partial edit must match the retained compiler when
its identity is known. Submit all three events together to change toolchains.

The promise resolves after the replacements are ready and a redraw has
been scheduled. Its result lists the passes fetched for this edit. Given
all three events, a change to one pass can reuse other active passes with
matching compiler, edition and artifact digests. An explicit refresh of
an unchanged set still checks the files. A newer request supersedes outstanding edits.
Pass an optional `AbortSignal` as the second argument to withdraw a pending
edit before the next frame. Studio does this if a newer save fails or changes
a shared helper while only one pass is ready. The optional third argument
receives `true` when the frame selects the prepared set or it was already
active, and `false` if a prepared set is withdrawn before selection.
Studio waits for this acknowledgement before promoting the files it serves
after a device restart. First use of each pass is tracked separately.
A failed fetch, mixed sources,
changed layout or device diagnostic leaves the
displayed shaders active. Rebuild the host and reload the page for a layout
change. Diagnostics use Hirsel source locations when the device points at a
mapped range, and WGSL positions for compiler-generated code.

Unchanged stages keep their modules. The presenter swaps the full set at
a frame boundary, invalidates cached panels when pipelines change and keeps
old pipelines alive until submitted work finishes. For undo, it also keeps
one previously displayed program per pass on the same device. After checking
the incoming product and interface, it can reuse the previous modules and
pipelines when both stages match exactly. A restored pass reports
`restored: true` and an empty `rebuilt` list. Failed or superseded edits
never enter this slot. A source-map change alone leaves the slot intact.
Closing the presenter or losing the device clears it. A retained scene can
redraw without a new machine paint. See the [interaction lab](../docs/interaction-lab.md#what-a-page-can-and-cannot-time)
for frame correlation. The production page starts no watcher or periodic fetch.

## Compositing

Group 0 binds the source view and sampler. Each draw uses a separate
92-byte push block in read-only storage at group 1 binding 0. The renderer
aligns successive dynamic offsets to the device's storage buffer limit.
The layer pass samples linearly and scales all four premultiplied channels.

Backdrop blur uses a nearest, clamp-to-edge sampler. Each tap starts at
a device pixel centre and uses the source texture's dimensions, including
the smaller horizontal intermediate. The presenter limits the blur radius
to 16 device pixels, so each pass takes at most 33 samples. The vertical
pass applies both panel and clip coverage. A negative panel radius selects
a squircle. Fully clipped pixels output transparent black, preserving the
destination under premultiplied blending.

## Headless Vulkan and Metal checks

Run `node check-native.mjs` from `ui_host_web` with `HIRSEL` pointing to Hirsel,
`GFX_ROOT` pointing to a Gfx checkout and `spirv-val` on PATH. Set
`VK_DRIVER_FILES` to the Vulkan driver's ICD manifest to select the adapter.
The law requires a physical GPU. It packs the selected Gfx checkout and its
shader dependency into one archive, then imports it into a separate consumer.

The check builds the scene, opaque and post plans with `--emit native`, for example
`hirsel build . --gpu scene.gpu.json --emit native -o target/scene_gpu.hirsel`.
It uses the same opaque and translucent fragments as the browser.
The native harness validates each submitted SPIR-V module for Vulkan 1.3
and compares every RGBA8 and D32 pixel against the same CPU fixtures as the
browser checks. It also checks the encoded draw range for the clipped pair.
The post fixtures use a full-size intermediate. Browser compositing,
cropped intermediates and shader reload are covered separately.

For Metal, keep `GFX_ROOT` set and run `node check-native.mjs --emit-native DIR`
with a new directory. The output includes the same consumer, cases, generated
products, Gfx archive and lock. With the Darwin arm64 target installed, run
from `DIR`

```sh
"$HIRSEL" build consumer --frozen --target aarch64-apple-darwin -o ui-metal \
  --grant Stdout --grant ReadOnlyDir=cases --grant Foreign=hirsel.ai/gfx@1/gfx/Gfx \
  --set build.root_limit=67108864
```

Run `./ui-metal` beside `cases/` on the Mac. This entry requires Metal.
Each plan uses its own shader library because all three export `vs_main`.
Check the adapter line to distinguish a virtualized Metal device.
The `msl` lines contain the exact source sent to Metal in base64.

## Browser checks

Use the Studio Playwright dependency and an installed Chromium. Set
`STUDIO_CHROME` to an executable path or an installed Playwright channel
and `HIRSEL` to the compiler under test. From `ui_host_web` run

```sh
npm ci --prefix ../tools/studio
node --test web/*.test.mjs
node check-scene.mjs
GPU_EDIT_ROUNDS=21 node check-post.mjs
```

The default adapter is SwiftShader. Set `STUDIO_WEBGPU=hardware` to require
a physical adapter. Both checks inspect the device that owns the canvas.
The scene check reads color and depth, including overlapping glyphs,
clipping and animated cards. An optional path to an archived `web` directory
adds a comparison with that renderer.

`SCENE_BENCH=100` measures completed frames for the grid, text, cards,
a full-size four-stop gradient, a moving stroke with glow and a moving
ClipCurve over overlapping translucent children. `SCENE_BENCH_SCALE` scales
the 64 × 48 canvas (default 4). The curves move by updating four heights.
The check samples the actual warm and final brush frames against CPU pixels
outside the measurement and rejects stale motion. Each JSON row includes
frame times, pass order, bytes uploaded per frame and total traffic.
`SCENE_BENCH_ROUNDS` repeats batches, alternating renderer order.

On devices with timestamp queries, set `SCENE_TIMESTAMPS=1` with 1 to 2048
frames. `passMs` sums render-pass durations per frame. `perPass` separates
the ClipCurve backdrop, children, composite and foreground draws. Query
resolution and readback happen after the batch.

The post check starts all three development sessions in a temporary directory.
It compares initial products byte for byte with the packaged JSON, saves
edits, checks refused changes and matches the first submitted frames to the
compiler events. Set `GPU_EDIT_ROUNDS=31` to time a series of opacity edits.
`saveToNoticeMs` ends when Node receives the first matching queue submission
notice. `readPixelsMs` measures the canvas copy and forced readback inside the
browser. `saveToReadbackMs` includes the file publication, browser transport,
animation scheduling, readback and transfer of every pixel to Node. The
browser provides no timestamp for display scanout. The independent
CPU pixel calculation uses a two-dimensional box sum and device-space
corner distances. It allows two channel levels for intermediate 8-bit storage
and final blending. Cases include maximum blur, fractional edges,
asymmetric corners, packed clip radii, squircle panels and layer opacity
outside the normal range.
