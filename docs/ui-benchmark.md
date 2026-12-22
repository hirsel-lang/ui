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
