# ui_host_android

Android Vulkan surface adapter for Hirsel UI's shared Vulkan drawing core (`native/vulkan_renderer.{h,c}`).

## Layout

- `native/android_surface.h`, `native/android_surface.c` — dedicated render thread, `VK_KHR_android_surface` callback, token-scoped `ANativeWindow` lifecycle, same-window surface-loss recovery, and JNI bindings.
- `kotlin/ai/hirsel/ui/HirselSurfaceView.kt` — `HirselRenderer` (owns the native render thread and survives `SurfaceView` recreation across rotations and backgrounding), `HirselSurfaceView` (`SurfaceView` + `SurfaceHolder.Callback` + `Choreographer.FrameCallback`), and `HirselFrameSink`.
- `proguard-rules.pro` — consumer R8/ProGuard keep rules for `HirselRenderer` native methods and JNI callbacks (`onRetryNeeded`, `onRendererError`).

## Contract

- All `hui_vulkan_*` calls run on one render thread owned by `HirselRenderer`.
- Each `surfaceCreated` allocates a monotonic surface token so a previous view's `surfaceChanged`, `onPause`, or `surfaceDestroyed` cannot affect a newer window sharing the same `HirselRenderer`.
- `surfaceDestroyed` blocks until the render thread has finished `hui_vulkan_detach` and released that token's `ANativeWindow`; the `VkDevice` and uploaded outlines/images stay alive until `HirselRenderer.destroy()`.
- `HirselRenderer` holds only a `WeakReference` to the active `HirselSurfaceView` and clears it on `surfaceDestroyed` / `onDetachedFromWindow`.
- `HirselSurfaceView.submitFrame` is safe to call from any thread (including threads without a `Looper`) and safe concurrently with `HirselRenderer.destroy()`.
- All `ByteBuffer`s in `HirselFrame` must be direct (`isDirect == true`) with capacity at least `words * 4` bytes; invalid buffers or out-of-range `imagesEdited` spans throw `IllegalArgumentException`.
- When `updateImages` is `true`, `imagesEdited == null` treats `[0, imagesWords)` as edited, an empty `LongArray(0)` marks an append-only upload, and non-empty `imagesEdited` gives pairs of half-open `[startWord, endWord)` word offsets.
- Negative `hui_vulkan_submit_frame` results call `hui_vulkan_detach`, attempt one `hui_vulkan_attach` with the same `ANativeWindow` if Android has not reclaimed it, and report the error via `HirselSurfaceView.onError` without looping if recovery also fails.
- Build with `-Wl,-z,max-page-size=16384`, package `.so` uncompressed (`android:extractNativeLibs="false"`), align with `zipalign -P 16`, and include `proguard-rules.pro` in R8-shrunk release builds.
