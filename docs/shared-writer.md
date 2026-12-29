# Shared Writer

`examples/shared_writer_app` is a small end-to-end collaborative writing consumer. The native
example and the web compute example use the same `writer.hirsel` view and event code. The window
shows two independent `ui_edit` rich text areas. Each area owns a real `hirsel.ai/crdt@1` Fugue
replica. Local inserts, deletes and bold, italic or underline marks become CRDT operations. The
wire is deliberately visible so edits can be made in both panes before clicking `Deliver one` or
`Deliver all`.

The package uses stable CRDT anchors when a remote operation arrives. The selection is resolved
after the operation, so a delayed peer edit does not move the caret by byte count. Ctrl/Cmd-Z and
redo are consumed by the example instead of running `ui_edit`'s local history. A local undo cannot
erase an operation that arrived from a peer.

## Native

From the repository root, run the Linux window directly.

```bash
export HIRSEL=/home/sam/.cache/hirsel/self-host/hirsel
export HIRSEL_CACHE_DIR=/home/sam/.cache/hirsel
mkdir -p target
"$HIRSEL" build examples/shared_writer --local -o target/shared_writer
./target/shared_writer
```

The program needs the same Wayland/Vulkan host capabilities as the other Linux examples. The
same binary falls back to `out/shared_writer.png` when no compositor is available. The
current example has no Store or Place adapter. Its CRDT state is portable with `crdt.save` and
`crdt.load`, but the reopen path is left for the pending Store/Place SDK surface. No network is
opened by the renderer.

## Web

The web package exports `open`, font staging and `step` through the standard WebAssembly host.
Build its SDK with `hirsel sdk ts examples/shared_writer_web --target wasm32-unknown-unknown -o
DIST/sdk`, then stage `ui_host_web/web`, its two WGSL shaders and the four font files beside that
SDK in the same layout as `examples/chat_web`. Serve the resulting directory and open its
`index.html`.

## Focused proof

The exact consumer law exercises a shared Unicode snapshot, concurrent Unicode inserts, delayed
delivery and duplicate delivery. It asserts both replicas verify, converge independently and keep
all text.

```bash
export HIRSEL=/home/sam/.cache/hirsel/self-host/hirsel
export HIRSEL_CACHE_DIR=/home/sam/.cache/hirsel
"$HIRSEL" test examples/shared_writer_app --local \
  --exact local/shared_writer_app@0/writer_tests/two_writers_converge_after_unicode_delayed_and_duplicate_delivery
```
