# iOS Metal Surface Host

UIKit window adapter for the shared Metal renderer (`native/metal_renderer.c`).

## Parts

- `native/ios_surface.h` and `native/ios_surface.m`: `HuiIOSSurfaceView` (`+layerClass` -> `CAMetalLayer` with `BGRA8Unorm`, `kCGColorSpaceSRGB`, `framebufferOnly = NO`, opaque) and a dedicated `QOS_CLASS_USER_INTERACTIVE` render thread. Every `hui_metal_*` lifecycle, upload, resize, and submit call executes on the render thread; the `CAMetalLayer` handle is cached on the main thread so UIKit APIs are never touched off-main.
- **Timing & mailbox:** `CADisplayLink` (60–120 Hz `preferredFrameRateRange`, requires `CADisableMinimumFrameDurationOnPhone = true` in `Info.plist`) runs only when attached, active, attached to a window, and a frame or retry is due. Producers post frames through a latest-frame-wins mailbox without waiting for drawing.
- **Scene lifecycle:** `sceneWillResignActive` pauses display ticks; `sceneDidEnterBackground` blocks until `hui_metal_detach` completes on the render thread (graphics only, never Hirsel). `sceneWillEnterForeground` resets the background failure latch once and re-attaches the same layer (preserving outline and image stores), resizes in exact pixels from layout bounds and `traitCollection.displayScale`, and redraws the latest frame even if unchanged. `sceneDidBecomeActive` resumes ticks without clearing a failure already reported during that foreground return (while still resuming after alert-only `sceneWillResignActive`).
- **UIKit-synchronized presentation:** When `setTransactionSyncEnabled:YES` is active (`layer.presentsWithTransaction = YES`), `hui_metal_take_pending_drawable` hands ownership of one retained `CAMetalDrawable` to the adapter, which presents it inside a main-thread `CATransaction` together with the UIKit change and releases it exactly once (including on replacement, detach, or view teardown). A frame's `transactionCommit` block runs on the main thread exactly once when that frame is first shown (including across `NOT_SHOWN` retries, redraw replacements, detach before first draw, and with transaction sync off) unless a newer posted frame replaces it; blocks must therefore set absolute UIKit positions. `presentSynchronouslyInCurrentTransactionWithInstances:` uses its own request slot so concurrent async posts cannot overwrite or hang it, wakes on failure/detach, presents only its own frame's drawable, and when shown drops any older pending posted frame (and its block) and stale retry/redraw flags while keeping a newer pending frame.
- **Failure handling:** `NOT_SHOWN` while attached retries on the next display tick. `on_lost` wakes the render thread, which calls `hui_metal_take_lost` and resubmits the latest frame. Persistent `FAILED` destroys the renderer, creates one replacement for the same layer, resizes, re-uploads retained stores, and retries once; another replacement is permitted only after the replacement draws cleanly with no lost frames for at least 16 frames and 250 ms, otherwise `onFailure` fires once and rendering stops until the scene next returns from the background.
- **Video frames:** Live `CVPixelBuffer` mapping (`hui_metal_map_frame` / `hui_metal_unmap_frame`) is not yet supported through `HuiIOSSurfaceView`.

## Building

Compile `native/metal_renderer.c` and `ui_host_ios/native/ios_surface.m` (`-fobjc-arc`) against `UIKit`, `Foundation`, `Metal`, `QuartzCore`, `CoreVideo`, and `CoreGraphics` for `arm64-apple-ios26.0-simulator` or `arm64-apple-ios26.0`.

The renderer includes `uber_metal_src.h`, which is generated from `shaders/`. Create it first, in a build folder that is on the include path together with `native/`:

```sh
python3 ui_host_darwin/native/embed-metal.py shaders "$build" > "$build/uber_metal_src.h"
```

## Frame hand-over

Producers (recorded assets or the live phone library) submit frames via `postInstances:...`: little-endian `u32` instance stream, optional outline and image stores, viewport size in points, scale factor, and packed `0xRRGGBBAA` clear color, with an optional main-thread `transactionCommit` block setting absolute UIKit state when moving native UIKit views in step.
