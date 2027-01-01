# WebGPU post-processing

Edit [post.hirsel](web/shaders/post.hirsel) to change group opacity or
backdrop blur. From `ui_host_web`, build the asset for `hirsel assets export`
and Studio with

```sh
hirsel build . --gpu post.gpu.json -o web/shaders/post.json
```

The [plan](post.gpu.json) selects the linked `web` product. The browser
loads [post.json](web/shaders/post.json) as one artifact, creates a separate
module for each stage and takes the entry names, resource slots and parameter
word offsets directly from the compiler. The host checks that it can supply
every named input with its declared type. The vertex stage has no bindings.
WebGL2 keeps its own renderer.

## Edit a running page

The example builds compile the pair into their output directory. To change
a running workbench, open it with `?post=dev`, edit the shader, then run
this command from the repository root.

```sh
hirsel build ui_host_web --gpu post.gpu.json -o examples/workbench_web/dist/web/shaders/post.json
```

Press **Ctrl+Alt+Shift+P** after a successful build. The console reports the
first submission that uses the new pair. An embedding page can instead call
`await app.reloadPost()` on the handle returned by `mountHirselApp`. The promise
resolves once both replacement pipelines are ready and a redraw is scheduled.
Its timing fields use the page's `performance.now()` clock in milliseconds.
See the [interaction lab](../docs/interaction-lab.md#what-a-page-can-and-cannot-time)
for frame correlation. No watcher or periodic fetch runs.

The newest request supersedes every outstanding edit. The presenter can
redraw a retained scene even when the machine has nothing new to paint.
The swap invalidates cached panels and retains the old pipelines through
completion of their last submission. A failed fetch, changed interface,
reordered field or rejected device pipeline leaves the current pair active.
After changing the interface, rebuild the host and reload the page.
Device errors use overlapping Hirsel source ranges when the compiler supplies
them. Generated code keeps its WGSL position.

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

## Browser check

Use the studio's Playwright dependency and a locally installed Chromium.
Set `STUDIO_CHROME` to an executable path or an installed Playwright channel.

```sh
npm ci --prefix ../tools/studio
node --test web/post.test.mjs
STUDIO_CHROME=/path/to/chrome node check-post.mjs
```

Set `HIRSEL` to select the compiler for the browser check. It rebuilds the
pair in a temporary directory, compares it byte for byte with the packaged
JSON, then compiles a blur edit. Chromium draws through the WebGPU presenter
using SwiftShader. The check compares all pixels before and after the edit,
a refused layout, an invalid device module and restoration. The independent
CPU calculation uses
a two-dimensional box sum and device-space corner distances. It allows
two channel levels for intermediate 8-bit storage and final blending.
The fixtures include the maximum blur radius, fractional edges, asymmetric
corners, packed clip radii, squircle panels and layer opacity outside the
normal range.
