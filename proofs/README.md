# Models and proofs

Two small pieces of the UI code whose mistakes a test rarely hits are checked here for every case
within a stated bound. Neither is a proof of the program: each says what it takes for granted, and
names the tests that hold the compiled code to it.

## Which rows a list builds

`lists/VisibleRows.lean` proves `covers`: for any list, any first and last row on screen and any
overscan, `vlist.paged` builds every row on screen, the overscan on both sides or all there is, no
row the list does not have, and never more than two pages and the overscan besides. The one
assumption is that the last row plus a page plus the overscan fits 64 bits; within it no checked
operation stops the program.

```sh
cd proofs/lists && elan run leanprover/lean4:v4.35.0 lean -DwarningAsError=true VisibleRows.lean
```

It prints the axioms used, which are Lean's three standard ones.

The Lean `paged` is copied by hand, because `hirsel lean extract` does not take `-` or `*` yet. The
statement is tied to the compiled function instead: `every_row_on_screen_is_built` checks the same
five claims on it for every overscan below 6, every length below 26 and every pair of rows below
28, and at the largest rows the assumption allows.

```sh
hirsel test ui_widgets --all --filter every_row_on_screen_is_built
```

Working out from the scroll offset which row is first is floating point and not covered.

## Who may touch a frame's draw list

`frames/FrameCopies.tla` models how a window hands copies of its draw list to the GPU and takes them
back: a new frame may only write a copy nobody reads, and what a frame uses may only be freed after
its completion handler ran, even if by then the window was closed and another one opened. The header
of the file lists the assumptions.

| Configuration | What it checks | Copies, windows, frames | Result |
|---|---|---|---|
| `FrameCopies` | Metal: safety, handlers in any order and late | 3, 2, 5 | holds, 4,822,056 states |
| `FrameCopiesProgress` | Metal: each frame is let go, each closed window freed, drawing goes on | 2, 2, 3 | holds, 8,224 states |
| `FrameCopiesFence` | Vulkan: both of these with fences | 2, 2, 4 | holds, 10,002 states |
| `FrameCopiesLateWitness` | A handler does run after its window was closed | 2, 2, 5 | found |
| `FrameCopiesUnfair` | Without fair completion there is no progress | 2, 2, 4 | fails, as it must |
| `FrameCopiesNoWaitNegative` | No wait for a free copy | 2, 2, 5 | fails `ReadsItsOwn` |
| `FrameCopiesNoHoldNegative` | Frames hold no reference | 2, 2, 5 | fails `NothingFreedIsUsed` |
| `FrameCopiesSignalFirstNegative` | The handler signals before it clears the flag | 2, 2, 5 | fails `AlwaysOneToFind` |

With TLA+ tools 1.8.0, about 45 seconds for the largest:

```sh
cd proofs/frames
java -cp tla2tools-1.8.0.jar tlc2.TLC -workers 2 -deadlock -noGenerateSpecTE \
    -config FrameCopiesFence.cfg FrameCopies.tla
```

The counterexamples of the broken configurations are the cases these tests run on the real code:

- Writing a copy that is still read: `frames_in_flight_keep_their_scene` in
  `ui_host_linux/native/gpu_test.c`.
- Closing or resizing with frames still out: `frames_without_a_window_can_be_read` and
  `effects_survive_resizing` in the same file, which run under the validation layer.
- A trace that arrives after its slot was given to a later frame: `hosts/frame_trace_test.c`.

On Metal `ui_host_darwin/native/trace_test.m` and `desktop_test.m` draw through these copies, and
only a Mac runs them.
