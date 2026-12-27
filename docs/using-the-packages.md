# Using the packages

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

## Replacing a web app

Keep the handle from `const app = await mountHirselApp(options)`. Call
`app.dispose()` before removing the canvas or mounting another app in the same
window. It detaches the host, cancels pending frames and closes the machine.
Repeated calls are safe. The page still owns the canvas, IME input and mirror root.

## The web frame limit

`wire_bytes` under `compute` in a web app's `hirsel.hdata` is the most bytes one frame may take, and Hirsel's default of 1 MiB is small for a full window. The first frame is the largest, because it carries every shape (128 bytes each), the outlines of every glyph on show, the pixels of every picture (4 bytes each) and the accessibility tree. Later frames carry changes. The first frames of the web examples:

| Example | 1180 x 820 | 3840 x 2160 |
| --- | --- | --- |
| `card_field_web` | 72 KB, 70 shapes | 72 KB, 70 shapes |
| `chat_web`, infinite history | 179 KB, 612 shapes | 457 KB, 2,673 shapes |
| `chat_web` | 367 KB, 1,243 shapes | 545 KB, 2,029 shapes |
| `workbench_web` | 463 KB, 1,599 shapes | 463 KB, 1,599 shapes |

They set `wire_bytes: 4194304`, over seven times the largest. Allow more for large pictures or fonts with many glyphs: a 1024 x 1024 picture alone is 4 MiB. `memory_pages` (64 KiB each) has to hold a frame as well. A frame over the limit stops the page with its size, the limit and the setting to raise.

## Boxes that let the pointer through

A box takes the pointer over its whole area even when it paints nothing. `NoPointerSelf` leaves the pointer to the box's children, so a press, hover or wheel beside them reaches what is underneath, like `pointer-events: none` on a parent with `auto` on its children. It covers one box, so give it to each unpainted box in a nest. `NoPointer` turns off the box and everything in it.

## Showing a QR code

`ui_qr` is optional and no other package needs it. Bind it and `hirsel.ai/qr`, then:

```hirsel
let code = qr.encode_text("https://example.org/join/314159265", qr.DEFAULTS)?
let shown = ui_qr.qr_code(ui_core.vnode.key_str("invitation"), code, 200.0, rr.scale_factor, string.from("QR code to join"))
```

It is always dark on light with a quiet zone, also in a dark theme. Each run of dark modules is one shape: about 230 for a link of 40 characters and 7,900 for the largest code, which is 1 MB and over the web's default frame limit.

## Which compiler to use

Every package here needs Hirsel 0.6.0, whose toolchain is written in Hirsel and which has no release yet. Hirsel 0.5.2-pre refuses them. Until 0.6.0 is out, use the compiler seed CI pins, [bootstrap-4f231391](https://github.com/hirsel-lang/hirsel/releases/tag/bootstrap-4f231391). The macOS packages need bootstrap-09acc7dd or a later one, because earlier seeds cannot read their `bundle` rows. Unpack the seed, put its directory first on `PATH` and export `HIRSEL="$(command -v hirsel)"` for the build scripts. What was seen to work with the earlier bootstrap-ccd1dfb6 on 2026-12-22:

| Target | State |
| --- | --- |
| Linux x86-64 | Checks, release builds, the GPU work and all tests. |
| Web | All three web examples build, and they run in Chrome with WebGPU and with WebGL2. A `build.sh` that stops leaves the last `dist/` in place. |
| macOS | On a macOS 27.3 virtual machine, every test that is not for Linux only passes, all the apps build, and the reference scenes match on Metal. [Pyra](macos-apps.md) installs, bundles and signs apps, and the [Swift services](macos-apple-services.md) build. |

A `--workspace` test run stops at the first package without an archive for your system, so CI goes through the packages one at a time, as in `hirsel test ui_core --all`.
