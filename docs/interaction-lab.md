# Interaction lab

Use a replay to reproduce a state change. Use a frame trace to find the slow
stage on real hardware. The two formats stay separate so a timing capture never
needs to contain what somebody typed.

## Catch a hitch

In Studio, use **⌥⇧⌘T** on macOS or **Ctrl+Alt+Shift+T** elsewhere to capture
the last five seconds when an interaction feels wrong. Use **⌃⇧⌘T** or
**Ctrl+Alt+Shift+H** to retrieve the latest frame that took more than 50 ms,
even if it happened minutes ago. Each capture holds up to
640 frames. The provisional threshold starts at the earliest timed input,
or at poll return for a frame with no timed input. Time spent asleep in the
event pump is excluded for those frames.

The recorder keeps one rolling history and one frozen history per traced
window. A later hitch replaces the frozen one. Closing the window discards
both. Only an explicit shortcut serializes a capture. Neither shortcut
changes the active page or clipboard. **Studio → Interaction lab** shows the
last retrieved capture. Copy it there, then paste it into the browser viewer.
An empty capture leaves the previous one in place.

The web Studio status bar links to the viewer. To generate a standalone copy
from this checkout with Node 22 or newer, run the following command.

```sh
node tools/studio/lab.mjs report --output /tmp/interaction-lab.html
```

Open the file locally. Import a trace or paste the JSON copied from Studio.
A frozen trace opens at the triggering frame. **Jump to hitch** returns there.
**Slowest frame** jumps to the longest confirmed input-to-display interval. Use the
slider and arrow keys to inspect surrounding frames. **Pin baseline** keeps
the current summary when you import the next capture. Match the build profile,
hardware, refresh rate, window size and workload. Repeat runs and compare
sample counts. A high percentile from a small sample can describe a single frame.

## Record a whole run

The histories above end with the last 640 frames. To compare two builds of the
renderer, record every frame of a fixed workload instead. On Linux
`examples/grid_linux` does this for the control grid that `examples/bench`
measures without a window, 16 by 36 cells of real widgets.

```sh
hirsel build examples/grid_linux -o out/grid_linux
out/grid_linux mixed changing > /tmp/run.json
out/grid_linux mixed changing 2880 alone > /tmp/alone.json
node tools/studio/lab.mjs trace --trace /tmp/run.json
node tools/studio/lab.mjs report --trace /tmp/run.json --output /tmp/run.html
```

`plain` has six simple kinds of control and `mixed` has twelve others. The
pointer goes to the next cell each turn. With `pointing` nothing else happens.
With `changing` a few values change each turn and half of them every 36, with
`one_edit` one control changes, and with `everything` all of them do.
A lap over every cell comes first and is not recorded. The number of frames
defaults to 2,880, five laps. Leave the pointer and the window alone while it
runs.

A run is a v5 capture with `run`, the number of frames, and `alone` in its
header. The reader takes it only when every frame from 1 to `run` is there, was
submitted and is not waiting for its callback. A run that lost a sample is an
error and never a shorter run.

The summary keeps three things apart under `run`:

- `cpu` is the time of the app's turn, of submitting the frame and of both. Waiting for a swapchain image is not in it and has its own line, `drawableWait`.
- `gpu` is what the timestamp queries report. In a normal run frames overlap. With `alone` the next frame starts when the GPU is done with the last one, so nothing else is in the way.
- `presentation` counts only frames whose display time the display hardware reported. Without any it has no samples, and the run says nothing about what a person would see.

An app records itself with `ui_host_linux.host.trace_run(window, frames, alone)`
and takes the capture with `trace_snapshot`. The macOS and web recorders keep
the 640-frame history only.

`examples/bench` counts the bytes of the same workload. `painted` was built in
that frame, and the rest of `scene` was copied from the frame before. The hosts
compare all of `scene` with what the GPU has. `changed` is the most they would
upload, and column 39 below is what they did upload.

## Record a regression

A suite supplies a factory for the compiled application, a list of scenes and
a matrix of assertions. The example in mmm is in `shell/replay/scenarios.mjs`.
The driver in `ui_test/replay.mjs` opens a new Wasm machine for each case. Its
clock advances only on a step. Each step delivers an entire event batch. Vary
boundaries with `partition`, including a shortcut and the next character in
one batch. Assert visible text, selection, focus and accessibility state at
meaningful checkpoints. Use fixed demo data and a virtual clipboard.

```sh
node tools/studio/lab.mjs check --sdk "$SDK" --scenarios "$SUITE" --output /tmp/check
npm ci --prefix tools/studio --ignore-scripts
node tools/studio/lab.mjs record --sdk "$SDK" --scenarios "$SUITE" --output /tmp/after --title Candidate
node tools/studio/lab.mjs report --run /tmp/after/run.json --baseline /tmp/before/run.json --output /tmp/compare.html
npm test --prefix tools/studio
npm run test:viewer --prefix tools/studio
npm run test:web --prefix tools/studio -- "$PWD/out"
```

The check command needs no browser. Record uses Playwright Core and local
Chrome to render the retained draw lists at each checkpoint. Set
`STUDIO_CHROME` to another installed Playwright Chromium channel, or to the
path of a Chromium, if needed. `test:web` draws the scenes `examples/gpu_diff`
left in `out/` with both web renderers and compares them with its CPU images.
A failed assertion still produces a run and a nonzero exit code. Compare
runs with the same scene IDs and ordered actions. The playback rate controls
review speed. The screenshots and accessible values come from the fixture
and will be embedded in the HTML, so use only data suitable for sharing.

For the optional six-step palette example, `tools/studio/references/build.sh
/tmp/interaction` checks out pinned Rune and GPUI sources, builds the two
reference apps, and saves PNGs plus revision IDs in `/tmp/interaction/references`.
Pass that directory to `report --references`. Rune uses its headless stepper
and GPUI uses its visual test renderer. The reference panels run a small shared
Rust model with a fixed result list. Only compare settled appearance and the
sequence of query states. These images provide no native latency measurement.

## Check an interaction against a performance budget

Use a separate budget for each workload, presentation mode and display
profile. Pass one array of decoded frames per round. Select the input
frames that belong to the workload, excluding setup and teardown. Check
the expected frame count, mode and hardware profile before comparing.

```js
import { measureInteraction, checkBudget } from './tools/studio/performance.mjs';

const measurement = measureInteraction(rounds, f => f.input && (f.mask & 64));
const checks = checkBudget(measurement, {
  p50:42000, p95:60000, gap95:70000, allGap95:70000,
  coverage:97.5, roundCoverage:95
});
for (const check of checks.filter(c => !c.pass)) console.error(check);
if (checks.some(c => !c.pass)) process.exitCode = 1;
```

The example limits are illustrative. Time limits are inclusive maxima
in microseconds. The median and p95 use confirmed inputs. Both gaps
measure p95 in presentation order within each round. The first uses
confirmed inputs and the second also includes intervening animation
frames. Nearest ranks use the pooled observations. Missing timing data
fails its check. Coverage is the minimum percentage of measured inputs
with confirmed presentations, both pooled and in the weakest round.
Each check reports the observed value, limit and units. When possible
it identifies the one-based round and trace frame at the percentile,
or the first missing presentation in the weakest round.

## Native host integration

Opt in with `poll_traced`, consume `trace_requested` and `hitch_requested`,
and dispatch the other indices once in order. Call `trace_detail` when
switching between `TRACE_ROUTING`, `TRACE_ACTIONS`, `TRACE_RECONCILE` and
`TRACE_HOST`. Call `trace_dispatch`, `trace_update` and `trace_layout` at the
corresponding boundaries. The normal presentation path attaches the
callbacks of Metal, or of Vulkan and Wayland. On Linux, call `deliver` once
after the last `dispatch`. Only request `trace_snapshot` or `hitch_snapshot` in response to
the user's shortcut. Both return the whole capture as JSON, or an empty string
when there is no frame to show. Call `root.reset_stats` once per turn so that the
counts are of that turn. Apps using `pump_into_root` do not allocate a recorder.

A v5 capture is `{"format":"hirsel.frame-trace.v5","window":1,"origin":0,"frames":[]}`.
`window` numbers the traced windows of one process. `origin` is the uptime in
microseconds at time 0, so captures of two windows line up in Perfetto. It is
the clock of Metal and AppKit events on macOS and `CLOCK_MONOTONIC` on Linux.
A whole run also has `run` and `alone`. Each row contains 42 unsigned integers. Readers also
accept v4 files with 36 columns, v3 with 33, v2 with 32 and v1 with the first 15.

| Index | Meaning |
| --- | --- |
| 0 | Increasing frame number |
| 1–2 | Input count and bit mask of event kinds from the [host protocol](../hosts/PROTOCOL.md) |
| 3–4 | Earliest timed input in this poll and end of poll |
| 5–8 | End of dispatch, update, layout and CPU paint |
| 9–11 | Return from drawable acquisition, command buffer about to submit, reported display time |
| 12–14 | Layout nodes, painted nodes and reused fragments |
| 15 | Arrival of the scheduled callback |
| 16–17 | GPU start and end reported by the completed command buffer |
| 18–19 | Start and end of kernel scheduling |
| 20 | Submitted commands awaiting a completion callback, including this one |
| 21 | Start of drawable acquisition, after uploads and accessibility sync |
| 22–23 | Recent display-link period and nominal minimum screen period in µs |
| 24–27 | Total µs in event routing, actions and focus, mid-poll layout, host signals |
| 28–30 | Longest dispatch step's start, duration in µs and kind (1–4 in the same order, 0 if absent) |
| 31 | Trigger on final frozen row (1 crossed by CPU, 2 crossed by presentation, 0 otherwise) |
| 32 | Presentation mode at submission (0 unavailable, 1 standard, 2 low latency, 3 synchronized resize) |
| 33 | Time the CPU returned from `waitUntilScheduled` for a resize transaction |
| 34 | Time the presentation callback arrived |
| 35 | Presentation result (0 no submission, 1 awaiting callback, 2 timestamp reported, 3 callback without a presentation time, 4 nothing can report one) |
| 36 | Number of the last input the recorder saw, counted from 1. The inputs of this frame are the last ones up to it |
| 37–38 | View calls and glyphs shaped in this turn |
| 39 | Bytes of instances, outlines and images written for the GPU since the frame before |
| 40 | Polls that returned since the frame before, including this one |
| 41 | Peak memory of the process in KiB (resident memory on Linux, physical footprint on macOS, the memory the page counts on the web) |

## What Linux can and cannot time

The Linux recorder writes the same rows. Vulkan calls the drawable a swapchain
image. GPU start and end are timestamp queries around the scene, brought to
`CLOCK_MONOTONIC` with calibrated timestamps. They are 0 on a driver without
`VK_KHR_calibrated_timestamps` or its EXT form. Columns 15, 18, 19 and 33
stay 0 because Vulkan reports no such steps. Mode 1 is the FIFO swapchain
and mode 2 any other.

A display time comes from the compositor through `wp_presentation`. It counts
only when the compositor runs on `CLOCK_MONOTONIC` and says that the display
hardware reported the completion. A compositor that itself draws into a window,
or to nothing, does not, and its frames get result 3. Without `wp_presentation`
every submitted frame gets result 4.

Wayland gives input in milliseconds of a clock it does not name. An event
whose time is not within the last five seconds of `CLOCK_MONOTONIC` counts
as an untimed input. Whole milliseconds make the event queue up to 1 ms longer
than it was.

`hosts/frame_trace_test.c` checks the ring, the frozen history, whole runs and
late callbacks. `ui_host_linux/native/gpu_test.c` checks that each row keeps its
own input, submission, GPU and display times through lost surfaces and devices.
Neither measures the latency of a display.

## What a page can and cannot time

`ui_host_web/web/frame_trace.js` writes the same rows for a page. Pass
`onCapture` to `mountHirselApp` to open it. The callback gets the capture when
the user presses a shortcut and hands it to the app, as
`examples/workbench_web` does. Time 0 is given as microseconds since 1970, so
captures of two tabs line up in Perfetto as well as their clocks agree.

The fourth argument to `onCapture(web, capture, hitch, shaders)` lists first
submissions of WebGPU shader editions within the capture. Each entry has the
same `window` and `frame` as its row. Use `generation` and `submission` to
group the scene, opaque and post passes that first drew together on the same device.
An unused pass only appears once a frame actually submits a draw with it.

Each entry names the `pass`, source `edition`, `interface` digest, `changed`
input paths and `rebuilt` stages. A comment can change the edition without
rebuilding a stage. When the page receives a `hirsel dev` event, `build`
also carries the artifact digest, compiler pin, origin and elapsed nanoseconds.
The entries in `build.phasesNs` sum to `build.elapsedNs`. Cache hits have no
backend phases. Local builds split the backend into decode, check, lower,
link, emission and process time, omitting unused steps. Compilation starts
after the watcher notices a save and finishes before browser delivery.
The page clock supplies `requestedUs`, `compilingUs`, `readyUs` and
`submittedUs` in microseconds since 1970. They mark fetch start, pipeline
creation start, readiness and the first submission using the edition.
The last equals the capture's origin plus column 10. A shader reload can
redraw a retained scene without a machine paint. See
[editing a running page](../ui_host_web/README.md#edit-a-running-page).

The first shader notice on a submission includes `traffic` for the whole
frame. If several passes change, count it once. In Perfetto, inspect **First use**
for the number of buffer writes and the bytes requested by each kind.
Scene uploads distinguish changed ranges, full writes into existing buffers
and uploads after growth. The two view blocks and each post draw's parameters
are separate. The texture copy count and logical bytes cover cached panels
and the final copy to the canvas. These numbers describe API calls. They
exclude internal driver traffic and shader accesses. The v5 frame's
`uploaded_bytes` still measures the payload delivered by the application.

A failed save leaves the current image visible. The Workbench shows the
failure over the canvas, with the original source excerpt and any related
locations provided by the compiler. Editing a shared helper can invalidate
several passes. The overlay clears when the full set recovers, including when
you undo the edit back to the version already on screen.

To export the joined trace, start the shader preview after building
the Workbench. Pick a file to overwrite on each capture.

```sh
node tools/studio/lab.mjs shaders --output /tmp/workbench.perfetto.json
```

Press **Ctrl+Alt+Shift+T** within five seconds of an edit, or
**Ctrl+Alt+Shift+H** for the last hitch. Wait for the terminal to report
the file and frame count. Open the file in Perfetto and select a slice
on **WebGPU scene**, **WebGPU opaque** or **WebGPU post**. The first two slices show fetch
and validation, then pipeline build or reuse. **First use** runs from
readiness to the frame that submitted a draw. A pass in an unopened panel
can spend that time waiting for the panel to appear.

The slice details give the frame, submission, device generation, source
edition, changed files, rebuilt stages and available compiler costs in
nanoseconds. The compiler uses a separate clock. Only the page intervals
appear on the timeline. The numeric v5 capture sent to the app stays the
same. The extra data goes to the selected Perfetto file.

Input times are `Event.timeStamp`, and moves that the browser merged into one
event all count. The poll ends when the animation frame's callback starts. The
machine has no clock, so columns 5 to 7 are 0 and the viewer shows one **Step**
from there to the end of paint. Column 10 is when the renderer's calls have
returned. There is no drawable to wait for, so columns 9 and 21 are 0.
Column 22 is the shortest interval between consecutive animation frames of the
last 250 ms. Column 41 is the memory of the machine, not of the browser.
Browsers round all of these times.

No browser tells a page when a frame was on screen, and neither WebGPU nor
WebGL2 puts GPU times on the page's clock. GPU and display times are 0,
every submitted frame has result 4, and no frame counts toward the latency
percentiles. A hitch on the web is one the page itself took over 50 ms to submit.

## Presentation on macOS

Standard uses display synchronization. An app can call
`ui_host_darwin.host.set_low_latency(window, true)` on its initial thread
to disable it for that window. Pass `false` to restore it. Check the returned
boolean before updating the control. This setting can reduce display wait
and can also cause tearing. During live resizing the host temporarily
synchronizes the layer and presents inside the AppKit transaction. It applies
the latest requested mode after handing off the final drawable.

During live resize, layout and hit testing follow every geometry change.
The Metal layer keeps a surface anchored at the upper left to avoid retiring
a drawable before display. The extra space in either dimension is bounded
by 256 points and one quarter of the visible dimension. A screen scale
change or the end of tracking returns to an exact fit. The final adjustment
carries no input timestamp.

In a traced loop, `ui_host_darwin.host.input_pending(window, limit_us)`
checks whether the most recent submission carried input and still awaits its
presentation callback. Use this query only for optional animation updates.
Always handle new input and required redraws immediately. The query returns
false once the specified time since submission has elapsed, even if the
window is occluded.

A timed resize event (mask 256) starts at its geometry notification.
Startup geometry without a timestamp is excluded. The mode on an earlier
trace is unknown. The viewer and Perfetto export keep that distinction.

Timestamps are microseconds from the start of the five-second window.
A zero timestamp means unavailable. Older traces cannot distinguish a
pending callback from one that returned zero. Since v4, column 35 tells
them apart. The callback arrival and the wait for scheduling are
diagnostics and can overlap other phases. Only complete input, submit and
display times contribute to latency percentiles. Several inputs can share one frame. Text input, key codes, pointer
coordinates, window titles and pixels are absent.

**GPU queue** spans commit to GPU start. **GPU execution** and **Display wait**
run from GPU start to end and from GPU end to the reported presentation.
These three intervals partition the time after submission. A scheduled callback
can arrive late and driver work can overlap other phases, so neither is added
to those intervals. Without usable GPU timestamps, the viewer shows a single
**Presentation** interval. **Older frames awaiting display** counts only
earlier commits with a confirmed presentation after this commit.

A display-link sample is the target timestamp minus the preceding timestamp.
The host reuses it for at most 250 ms. Activity on a paused link can request
a single sample without scheduling another app frame. The nominal period is
shown separately when a recent sample is unavailable. Neither value measures
physical scanout. The longest dispatch step has its own Perfetto track. The
four totals appear as arguments on Dispatch because they can span several
events in one poll.

```sh
node tools/studio/lab.mjs trace --trace "$CAPTURE" --output /tmp/frames.perfetto.json
HIRSEL=hirsel ui_host_darwin/native/test-trace.sh > /tmp/metal-smoke.json
```

To open an individual frame, append `#frame=42` to the URL of an offline
report with an embedded trace. Use the frame number in column 0.
Reports without a matching frame keep their usual starting selection.

The exported file contains a time interval per observed phase for Perfetto.
The smoke test checks AppKit timestamps, a shortcut, the bounded buffer and
Metal callbacks using synthetic events in its own process. It is a host test.
Use the application itself for an end-to-end recording.
