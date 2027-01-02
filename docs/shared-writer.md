# Shared Writer

Two people can edit the same draft from separate Linux windows, browser tabs or one of each.
Each runs [the same editor](../examples/shared_writer_app) with its own Fugue replica.
A [Place](../examples/shared_writer_place) orders accepted revisions in a disk-backed Store.
Only the hosts open connections. The native host uses Runner's typed client and the web host
uses the generated Place bindings. The web page passes the same encoded application values
to and from the Hirsel WebAssembly module.

## Start the Place and two windows

From the repository root, with the current Hirsel toolchain, build both executables and
start the Place.

```bash
export HIRSEL=/home/sam/.cache/hirsel/self-host/hirsel
export HIRSEL_CACHE_DIR=/home/sam/.cache/hirsel
mkdir -p target out/writer-store
"$HIRSEL" build examples/shared_writer_place -o target/writer-place
"$HIRSEL" build examples/shared_writer -o target/writer
./target/writer-place
```

In separate terminals in the same directory run `./target/writer 1` and
`./target/writer 2`. Each writer number is a durable editing identity. Use each number
in only one active client. Linux needs Wayland, Vulkan and the Liberation TrueType fonts.
Without a compositor, the executable draws the initial screen in `out/shared_writer.png`
and exits.

## Capture two edits on one host clock

Start the second client with `./target/writer 2 --trace`. Wait for both writers to show
**Live**. Type one character in writer 2 and wait for writer 1 to see it. Have writer 1
type a reply within four seconds.

After half a second without edits the native client writes the five-second host trace in
`out/writer-2.frames.json`. Its companion `out/writer-2.events.tsv` keeps up to 128
observations. Each row gives the monotonic time in microseconds, then `local` and the
outgoing request number or `peer` and the last incoming edit revision in the update.
Local time starts at input dispatch to the editor. Peer time starts just before applying
a live subscription update. Startup replay and cursor changes do not count as peer edits.

When two distinct frames show those edits, the client writes `out/writer-2.receipt.json`.
Each recorded draw uses the paint timestamp and sequence of the actual host frame.
A frame containing both edits is skipped. The example runs the incremental profile.
To validate the receipt, build the benchmark importer and pass the name relative to `out/`.

```bash
"$HIRSEL" build examples/bench -o out/bench
out/bench receipt incremental writer-2.receipt.json
```

The native receipt includes presentation only when both frames have timed Wayland
presentation feedback on the same monotonic clock. A callback without a hardware
timestamp leaves both presentation fields null.

## Supply a portable paint observation

The same native trace can also produce `out/writer-2.paint.json`. This file describes
the document immediately before the local edit. The portable workload identifies a
shape by its initial Unicode scalar and paragraph counts.

| Initial scalars | Paragraphs | Profile |
| ---: | ---: | --- |
| 100,000 | 1,000 | `100k_chars` |
| 100,000 | 10,000 | `10k_short_paragraphs` |
| 100,000 | 1 | `one_giant_paragraph` |

Use the corresponding draft and make the local edit first. The peer must edit in a
later frame. Both frames must have increasing display times from Wayland hardware
completion feedback on `CLOCK_MONOTONIC`. The Linux recorder attaches each callback
to its frame number. Its display timestamp supplies the presentation time, even
when the callback arrives much later.

For the first row, pass the file contents to the portable workload executable.

```bash
writing 100k_chars incremental "$(<out/writer-2.paint.json)"
```

The shape identifies the host observation. It does not verify the draft's wording,
formatting or edit sequence. The starter draft has no matching shape. Starting a
trace clears previous receipts, and each capture removes the paint file if the
shape or timing evidence is missing. Web and headless runs cannot produce this file.

## Open a browser instead

With the Place still running, stage the browser assets and serve them locally.
Each build uses a new directory so generated modules from different builds cannot mix.

```bash
dist=$(mktemp -d target/writer-web.XXXXXX)
"$HIRSEL" sdk ts target/writer-place --browser-only -o "$dist/live/main"
"$HIRSEL" sdk ts examples/shared_writer_web --target wasm32-unknown-unknown -o "$dist/sdk"
cp examples/shared_writer_web/index.html "$dist/"
mkdir -p "$dist/web/shaders"
cp ui_host_web/web/*.js "$dist/web/"
"$HIRSEL" build ui_host_web --gpu scene.gpu.json -o "$dist/web/shaders/scene.json"
"$HIRSEL" build ui_host_web --gpu opaque.gpu.json -o "$dist/web/shaders/opaque.json"
"$HIRSEL" build ui_host_web --gpu post.gpu.json -o "$dist/web/shaders/post.json"
mkdir "$dist/fonts"
fonts=/usr/share/fonts/truetype/liberation
cp "$fonts/LiberationSans-Regular.ttf" "$dist/fonts/regular.ttf"
cp "$fonts/LiberationSans-Bold.ttf" "$dist/fonts/bold.ttf"
cp "$fonts/LiberationMono-Regular.ttf" "$dist/fonts/mono.ttf"
cp "$fonts/LiberationSans-Italic.ttf" "$dist/fonts/italic.ttf"
python3 -m http.server 8795 --bind localhost --directory "$dist"
```

Open `http://localhost:8795/?writer=1` or `http://localhost:8795/?writer=2` on
the machine running the Place. Both listeners are local to the machine. Use a current browser
with WebAssembly, WebGL2 or WebGPU, local storage and typed-array base64 support.

To capture a browser receipt, add `&trace=1` to the writer URL. Use the same two edits
and press **Ctrl+Alt+Shift+T** within five seconds. Save the downloaded JSON under
`out/` for the same importer. The browser recorder needs a single timestamped input on
the local edit frame. It uses the event and paint timestamps on the page clock, with
presentation left null. A receipt without presentation cannot measure display latency.

## Try a concurrent edit

* Select some words and choose Bold, Italic or Underline. The other writer's last published
  selection appears in teal. The footer gives both endpoints, including their direction.
* Choose **Work offline** and make more edits. The other writer can keep working, remove a
  passage or choose **Compact**. Restart the Place with the same command. Reopen the offline
  writer or choose **Reconnect**. Each client reads the ordered changes it missed and
  carries its unconfirmed edits through the logged compaction.
* Select a passage, enter a note in Review and choose **Comment**. Comments may overlap.
  Previous and Next visit them. A detached note keeps its original quote. **Find next**
  searches the draft for the text in Review and wraps around.
* Enter a replacement and choose **Suggest**. Before accepting, have the other writer
  replace the passage and type the original words back. Acceptance checks the original
  character IDs and expected text inside the Store transaction. It reports a conflict
  even if a visually identical passage now occupies the same offset.
* Accept a fresh suggestion. Undo and redo act on this writer's text changes, including
  an accepted replacement as one action. They do not restore a saved copy of the document.
  Formatting changes are explicit operations outside the text undo stack.
* **Revisions** lists recent changes. **Close** resolves a note or declines a suggestion.

## Propose a change from code

Capture the original passage with `doc.doc.quote(text, lo, hi, revision)` before sending it
for review. The offsets are Unicode scalar positions. Pass that same quote and the suggested
replacement to `writer.writer.propose` when the result arrives. Like **Suggest**, this only
queues a review. Acceptance is a separate action. An agent can use this entry point from
either writer session. The example runs without a model or any external service.

## Persistence and bounds

The Place keeps a document snapshot, the accepted changes in order, and a receipt per
writer and request number. A retry must match the original payload. A subscription returns
up to 16 changes at a time and the other writer's last cursor. Cursor updates skip the
document history. They remain visible as last known positions after a disconnect.

A native draft lives in `out/writer-1.draft` or `out/writer-2.draft`. The browser stores
each draft under its own writer number in local storage. A draft holds the confirmed Fugue
snapshot, pending requests, counters, text history, selection and review text. Reopening
restores the author counter and next request number before the library replays the draft. A conflicted replay keeps the local draft. Uncommitted
input-method text stays local. If an edit interrupts it, **Recover composition** inserts
the held text at the new selection.

This is a small-document example. A request is limited to 32 KiB and a saved Fugue image
to 8 MiB. The browser's storage and compute limits can be smaller. The Store rewrites the
snapshot on each accepted change. Compact removes text tombstones and keeps revision history.
Text edits refresh styles in the affected paragraph range. Opening and compacting refresh
all styles. The editor builds the visible paragraphs with a small margin. Each has a stable
row ID and a measured height, so inserting a paragraph above the visible text keeps the
reader's place. A single long paragraph still lays out as a unit. The example uses two fixed writer numbers and one document per Store.

## Focused check

The test starts a disposable disk Place, opens two independent Runner clients, delivers
duplicate operations and query images, saves a draft offline and restarts the Place. It checks
Unicode input, clearing a style across an emoji, a missing replay dependency, a mismatched
receipt, selections, concurrent changes through compaction, stale and accepted
suggestions, a lost reply and author-scoped undo and redo.

```bash
"$HIRSEL" test examples/shared_writer_place --local \
  --exact local/shared_writer_place@0/journey/two_writers_reopen_across_compaction \
  --grant Fs --grant Net --grant Random --grant Clock --grant Tasks --grant Telemetry
```

To check wrapping, hit testing, selection and the scroll anchor on a longer document, run
the focused viewport test.

```bash
"$HIRSEL" test examples/shared_writer_app --local \
  --exact local/shared_writer_app@0/writer_tests/anchored_viewport_follows_edits_above_visible_paragraphs
```
