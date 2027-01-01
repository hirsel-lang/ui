# WebGPU post-processing

Edit [post.hirsel](web/shaders/post.hirsel) to change group opacity or
backdrop blur. From `ui_host_web`, regenerate the browser asset with

```sh
node build-post.mjs
```

The script runs `hirsel build . --gpu post.gpu.json -o PATH` from this
package. Set `HIRSEL` to select a compiler executable. The script forwards
`--release` and `--remote` to the build. The [GPU plan](post.gpu.json)
selects the `web` product and the `vs_main` and `fs_main` entries. Source
paths are relative to the package directory.

The compiler links the stages and writes their WGSL and ordered fields
as JSON in a temporary directory under `target/`. The script cleans up
that directory, checks field names, types and positions against the renderer
and combines the two storage-profile stages in [post.wgsl](web/shaders/post.wgsl).
The vertex stage has no resource or push declarations. The asset path stays the same for
`hirsel assets export` and the example hosts.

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
node build-post.mjs --check
STUDIO_CHROME=/path/to/chrome node check-post.mjs
```

The build check compares the generated WGSL byte for byte with the
checked-in asset and leaves it untouched. The browser check draws scenes
through the actual WebGPU renderer in an isolated page. It compares all
pixels with an independent CPU calculation using
a two-dimensional box sum and device-space corner distances. It allows
two channel levels for intermediate 8-bit storage and final blending.
The fixtures include the maximum blur radius, fractional edges, asymmetric
corners, packed clip radii, squircle panels and layer opacity outside the
normal range.
