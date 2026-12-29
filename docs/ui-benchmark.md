# Interface benchmark

`examples/bench` runs named interface workloads without a window, from an input to the finished
draw list. Each run says how long its frames took, how much work they did, and whether they showed
the right thing. A run that shows the wrong thing fails, however fast it was.

## Commands

```sh
hirsel build --release -o out/bench examples/bench
out/bench list                                       # the workloads, their size and sample counts
out/bench check controls                             # briefly and twice: the result and the counts
out/bench run controls.mixed.one_edit to=base.jsonl rounds=3 profile=release rev=COMMIT host=NAME
out/bench compare base.jsonl candidate.jsonl noise=again.jsonl
```

A workload is named in full or by how its name starts; `all` takes every one. Files are read and
written under `out/`. `again.jsonl` is a second run of the *base* build: `compare` uses it to say
how far two runs of the same build come apart.

`compare` fails when the candidate does more counted work (views, layout, painting, glyphs, records),
and refuses files that are cut short, of other inputs or with a wrong result. `slack=5` lets 5% more
work through. Times are printed and never fail a run, because they depend on what else the host does.

`check` runs each workload twice from one seed. When it fails it prints the command that repeats the
failure, such as `bench check inbox.far seed=7`.

## Find what a slow frame does

1. `out/bench run WORKLOAD` prints percentiles and the work of a frame. Many nodes laid out for a
   small change means the change was not kept local. Few nodes and a long time means one of them is
   expensive.
2. Without `to=`, the last line is the record. `ns` holds every sample in order, so the slowest
   frame can be found and repeated with the same seed.
3. `hirsel prof run` samples the program, and `prof top`, `prof callers` and `prof costs` lead from the
   time to the function, its callers and the expression that copied or allocated. Keep profiled runs
   out of comparisons.

For frames in a real window see [the interaction lab](interaction-lab.md#record-a-whole-run).

## What the clock holds

| Program | The clock stops when | Not in it |
|---|---|---|
| `examples/bench` | the draw list is finished | anything a GPU does |
| `examples/bench_gpu` (Linux) | the frame was submitted to Vulkan, drawing into a kept image | GPU completion, reading back, presentation |

`bench_gpu` also records `gpu_ns`, how long the GPU drew each frame it reported, and `held_back`, the
frames before which the clock stood still because the GPU was still busy with an earlier one. When
`held_back` is not zero, the GPU and not the program set the pace.

Neither program can tell how soon a person sees a frame. What a run could not observe is listed in the
record as `unavailable`.

## BamboUI and the inbox toolbar on Linux

The [dashboard](https://github.com/Scrakk-Team/bamboui/blob/ca63684ee48a6bdbeffce7cd3bd55f5771c33708/examples/random_bench/view.cpp)
and [deep tree](https://github.com/Scrakk-Team/bamboui/blob/ca63684ee48a6bdbeffce7cd3bd55f5771c33708/examples/deep_tree_bench/view.cpp)
follow BamboUI Contributors’ Apache-2.0 examples at `ca63684ee48a6bdbeffce7cd3bd55f5771c33708`.
Both use 1080 × 760 at scale 1, xorshift32 from 0x5EED1234 (the fixed seed overrides
`seed=`) and frame zero at mount. The 25 cards consume four words each, including the unseen
code. The 32 leaves consume three. Every tick changes both dashboard labels and 32 bar
heights, or four leaf values, 32 progress widths and the frame label. Frame numbers are
logical 60 Hz ticks replayed without sleeping. `frame` records the step *before* each sample.
With four warmups the 120 samples show frames 5–124. `observed.scene_frame` identifies
the final picture.

Use the bundled, unmodified [Inter Regular 4.001](../examples/bench/Inter-Regular.ttf)
([SIL OFL 1.1](../examples/bench/Inter-OFL.txt)) from the pinned example for both face
slots. Its SHA-256 is `40d692fce188e4471e2b3cba937be967878f631ad3ebbbdcd587687c7ebe0c82`.
The file is the same. Hirsel uses the regular outlines for both slots, snaps flex edges
to device pixels and has its own shaper. BamboUI requests several weights. The geometry
laws pin snapped card, bar and leaf bounds. Cross-toolkit pixel equality is unverified.

```sh
mkdir -p out
cp examples/bench/Inter-Regular.ttf out/
hirsel build --release -o out/bench examples/bench
hirsel build --release -o out/bench_gpu examples/bench_gpu
set -- font=Inter-Regular.ttf strong=Inter-Regular.ttf
out/bench check bamboui "$@"
out/bench check inbox.blur "$@"
for case in bamboui.dashboard.idle bamboui.dashboard.fixed bamboui.dashboard.reflow             bamboui.deep_tree.idle bamboui.deep_tree.fixed bamboui.deep_tree.reflow             inbox.blur.local inbox.blur.distant; do
    out/bench run "$case" "$@" profile=release
    out/bench_gpu run "$case" "$@" profile=release
done
```

| Suffix | Work | Peer configuration |
|---|---|---|
| `idle` | Keep frame zero. Separately observe the quiescent process over 500 ms. | `BENCH_ANIM=0` |
| `fixed` | Retain static regions, update live values and hold split gaps and weights at frame zero. Count any layout this still triggers. | Default animated path |
| `reflow` | Rebuild the dashboard and request full layout with the original fixed grid. In the deep tree vary gaps 2–4 and swap grow weights 5/6 across the first five of twelve levels. | `BENCH_LEGACY_REBUILD=1` |

Do not compare one suffix with another. The dynamic tree in
[the earlier report](https://github.com/Scrakk-Team/bamboui/blob/ca63684ee48a6bdbeffce7cd3bd55f5771c33708/docs/en/benchmarks/vs/gpui/gpui_03.md)
differs from today’s default. Replay checks the timed draw list, pixel hash, hit
geometry, commands, focus and accessibility against a new render. The GPU additionally
compares readback bytes against a fresh session. Failures make the command fail.
`work` counts visits, glyphs shaped and changed scene records over measured frames.
`observed.rebuilt_nodes` counts constructed view nodes including region wrappers and
kept placeholders in the untimed replay. Changed records count scene changes independently of uploads.

Both blink cases render [the real inbox](../examples/review_inbox/inbox.hirsel) at 1100 × 720.
An identical 4 × 16 marker precedes its radius-10 overlay, either beneath it or 286 px
higher. Checks cover both phases, including changed local toolbar pixels and unchanged
distant toolbar pixels.

### Linux offscreen frame statistics

For active dashboard, deep-tree and inbox runs, `bench_gpu` takes the host's
`frame_stats` and `drawn_ns` once after each `make_room`. The two in-flight slots
are allocated lazily. The last two measured submissions retire outside the timer.
`observed.frame_stats` holds the complete ordered session through the final sample.
Token 1 is the mount, tokens 2–5 are warmups, and tokens 6–125 are the 120 samples.
Only those samples contribute to totals and timing summaries. CPU and idle rows
leave the host counters unavailable.

| Field in each retirement | Meaning |
|---|---|
| `upload_bytes` | Bytes written into GPU mappings |
| `blur_copied_bytes` | Source texels copied in bytes, excluding cache restoration |
| `blur_horizontal_pixels`, `blur_vertical_pixels` | Actual filter pass extents after scissoring |
| `scratch_bytes`, `scratch_high_water` | Vulkan blur image allocations across both slots and the session peak |
| `reuse_hits` | Cached panels restored in this frame |
| `blur_ns`, `drawn_ns` | Device time for source copy and filter passes, and for the entire draw, respectively |

The totals under `observed` sum uploads, copies, horizontal and vertical pixels and
hits. `blur_filtered_pixels` sums both passes. `scratch_bytes` is the maximum sampled
allocation. `blur_scratch_bytes` and `scratch_high_water` report the session peak.
`frame_stats_source` identifies `ui_host_linux.host.frame_stats`.

A hit-only frame has no `blur_ns`. Missing queries or more than 31 misses in a frame
also leave it absent. A measured zero is written as 0. `blur_median_ns` is the
nearest-rank p50 of present samples and is absent when there are none. Software
timestamps use separate `software_blur_ns` and `software_drawn_ns` fields and
`software_blur_median_ns` in the summary. The portable rows track the counters
available on both renderers. The UI suite reader also accepts optional timings.

### Process and host clocks

Start a separate process per case. Only the first case of the first round has startup
observations. The program reads Linux `/proc/self` through a read-only grant. It subtracts
the process start tick from boot-clock timestamps at the first view construction
and just after Vulkan submission. The start tick has 10 ms resolution and includes
time before exec. `main_to_build_entry_ns` separately starts at program entry. CPU
draw-list completion has no submit time. No offscreen run observes presentation.

Idle CPU counts process user and system ticks, also at 10 ms resolution. Voluntary
switches across a stable set of threads approximate wakeups and include the sampler’s
own sleep. Involuntary switches are separate. The short `ns` samples for idle time only
the no-change frame check. Memory comes from smaps_rollup (RSS, PSS and anonymous)
and status (RssFile) before the parity replay. Mapped libraries do not prove which
device rendered. Check `renderer` too. Compare repeat runs under identical ICD settings.
For example, on hosts providing these manifests, run each command in its own process.

```sh
VK_DRIVER_FILES=/usr/share/vulkan/icd.d/intel_icd.json out/bench_gpu run bamboui.deep_tree.idle "$@" profile=release
VK_DRIVER_FILES=/usr/share/vulkan/icd.d/lvp_icd.json out/bench_gpu run bamboui.deep_tree.idle "$@" profile=release
```

Omit the prefix to preserve loader defaults or your existing choice. The library never
changes driver selection here. Hardware frame durations appear in `gpu_ns` when
available. Software Vulkan timestamps go in `observed.software_vulkan_ns`. Neither
time isolates blur. Absent hardware, upload and presentation observations are listed
under `unavailable`.

`observed.host_clock` binds a host-monotonic input and draw to a local frame and
workload profile. `out/bench receipt incremental FILE` and `full_recompute` validate
a Shared Writer host observation under `out/` and print the collab-writing JSON on
the last line. Supply `source=shared_writer`, `host=native` or `web`, matching
`profile`, distinct `local_frame` and `peer_frame`, `local_input_ns`, `local_draw_ns`,
`peer_edit_ns` and `peer_draw_ns`. Pass both presentation timestamps
(`local_present_ns`, `peer_present_ns`) only with real host feedback in the same
clock domain and `presentation_callback` set to `wp_presentation.presented` or
`MTLDrawable.presentedTime`. The importer checks the declaration and order.
Only the platform can establish the observation. Draw-only receipts lack presentation
and cannot feed the complete collab-writing paint comparison. Neither GPU submission
nor requestAnimationFrame counts as a presentation callback.

### Import a BamboUI log

Use `bench import` as below with `peer=bamboui`, `license=Apache-2.0`, the full pin,
`source=examples/random_bench/view.cpp` or `examples/deep_tree_bench/view.cpp`,
and `benchmark` set to that example directory followed by the mode, e.g.
`deep_tree_bench.fixed` for `bamboui.deep_tree.fixed`. Use the two Inter hashes,
width 1080, height 760, scale 1, zero warmups, one sample, one operation and
`growing=false`. Set `clock` to `FIRST_RENDER_US` and `boundary` to
`main to build() entry (FIRST_RENDER_US)`. Each raw log must have exactly one such
line. `pair` prints entry times separately and refuses ratios, including for three
valid rounds. The FPS log cannot supply per-frame timings.

The existing [portable workload](../workload.json) runs the six CPU cases, two
Vulkan blur cases and a separate Vulkan startup/memory/driver row. Select e.g.
`--rows ui/deep-tree-fixed --rows ui/inbox-blur-local --rows ui/startup-memory-driver`.
The UI suite also accepts offscreen receipts with per-frame hardware times when present.

## Beside other toolkits

Some workloads repeat, step for step, a case of another toolkit's own benchmark:

| Ours | Theirs | Source, at the revision followed |
|---|---|---|
| `rune.dynamic_list_churn_virt`, `rune.rebuild_50k_*`, `rune.resize_10k_*` | Rune, same names | [lists.rs](https://github.com/anomalyco/rune/blob/1d6ebfb311180ac2d591df58555df4571419e1d6/examples/perf-bench/src/lists.rs#L275-L451) |
| `rune.editor_typing` | Rune `editor_typing` | [editor.rs](https://github.com/anomalyco/rune/blob/1d6ebfb311180ac2d591df58555df4571419e1d6/examples/perf-bench/src/editor.rs#L78-L125) |
| `gpui.submitted.repaint-N`, `hover-N`, `scroll-N` | GPUI `refresh-N`, `hover-N`, `scroll-N` | [dashboard_table.rs](https://github.com/zed-industries/gpui/blob/2bb35aa7117c7b0ff138026fa4c451ed7e654ab6/crates/gpui_platform/benches/dashboard_table.rs#L218-L378) |

[Rune](https://github.com/anomalyco/rune) is by Anomaly, under the MIT license.
[GPUI](https://github.com/zed-industries/gpui) is by Zed Industries, under the Apache License 2.0.
The workloads here are written anew in Hirsel. None of their code or assets is in this repository, and
no command here needs either toolkit.

Their numbers come from their own binaries, run by you on the same host:

1. Build the peer's benchmark at the revision above and note the SHA-256 of the binary.
2. Run it and `out/bench run WORKLOAD` (or `bench_gpu`) in turn, at least three rounds each, with the same
   CPU affinity, and pass both font files the peer uses: `font=FILE strong=FILE`.
3. Describe the peer's side in a JSON file with the fields of `Peer` in `examples/bench/peer.hirsel` and an
   empty `rounds`. List under `differences` whatever you know is not the same.
4. `out/bench import PEER.json RAW... to=peers.jsonl` reads what the peer wrote: Rune's `--out` file, or
   Criterion's `CASE/base/sample.json`.
5. `out/bench pair ours.jsonl peers.jsonl`

`pair` prints a ratio only when both sides have three rounds of the same case, inputs, fonts, clock,
renderer and host, and no known difference. Otherwise it says what is missing. Two things it cannot see:

- **A busy host.** Look at the spread of the rounds it prints. When the two sides overlap, or one side
  varies as much as the difference between them, there is no result.
- **A peer that waits for the GPU.** GPUI's clock runs on while it waits; ours stands still. At 30 rows
  GPUI's step is about as long as its GPU frame, so list that as a difference.

Two draw lists or two GPU frames are not the same work only because the picture is. Compare `gpu_ns` with
GPUI's own GPU time separately, and do not add it to the step.

## The general suite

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

[Record a whole run](interaction-lab.md#record-a-whole-run) shows the last workload in a window.

## Models and proofs

Two parts whose mistakes a test rarely hits are also checked by a proof and a model:
[proofs](../proofs/README.md).
