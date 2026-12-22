# Retained interactions

This is the target contract for application UI. A target requires a passing consumer on the named platform before it can be advertised as supported.

A user can fling through a live review inbox, start a Japanese reply, switch from a split view to a compact pane and finish typing while other people update the review. The same document keeps its draft, selection and undo history. Approving an obsolete version never approves its replacement. A scroll within available content costs no application view calls, paragraph layout or uploads of unchanged instances.

## Library contract

Keep ordinary typed Hirsel view functions, the authority-free core, retained arena and existing rendering backends. Only the executable grants capabilities. An optional application session consumes bounded whole updates in order and wakes an idle window. Local UI works without a service. Domain concepts such as patches belong in the consumer.

1. **View.** Give each reusable region a stable key, explicit typed input and a pure view function. Reuse requires equality of all observable inputs including enabled state, command payload, environment, font metrics and constraints. For large inputs use revisions owned by the data producer. Remove hand-maintained memo hashes from callers. Hashes can accelerate lookup but collisions must preserve correctness. A historical counterexample is the Studio display of 8410 and 8490 microseconds. Both truncate to bucket 84, yet their rounded labels differ. Test it. Track individual reads, absent keys and ranges if parent reevaluation is shown to dominate.
2. **Picture.** Consume the measured result to publish immutable ordered drawing chunks, resource versions, hit regions, semantic nodes and command references together. Reject stale measurement replies after changes to constraints, fonts, content or surface generation. A partial build can never receive input. Keep the last complete usable picture until replacement. Retain the identity of the committed sample for event routing and record presentation confirmation separately.
3. **Motion.** Keep one scroll position per container. Preserve an anchor item and inset through changes of height, insertion and reordering. Define deterministic fallback when the anchor disappears. Use keyed curves evaluated at absolute display times. Retarget from the last displayed state, preserving velocity where applicable. Respect OS-provided momentum exactly once and use shared decay where needed. Honor reduced motion.
4. **Sample.** Write into preallocated storage without allocation or application callbacks. Start with translation, clip, declared opacity groups and clamped scroll relationships for sticky headers and thumbs. Derive drawing, input and accessibility bounds from the same sampled geometry. Snap after translation. Size or glyph scale changes invalidate layout as needed. A blur reads the current backdrop. A faded group composites as one unit. Never expose unmounted rows. Replenish the bounded visible margin and clamp to valid content at exhaustion.

A clip is one shape: a rectangle with a radius per corner. A clipping node cuts its children to its own shape inside its border, nested clips intersect, and paint, pointer hits and the CPU reference all read the same shape, so what a clip cuts away cannot be pressed. A sticky header is the header node itself. Compose holds it at the top of its scroll view, bounded by the next sticky sibling or the end of its parent, and composes and paints it after its siblings. A virtual list keeps the header of the section above its window built, so the row that holds takes presses, focus and assistive actions like any other. There is no second copy.

Keep input, hit testing, sampling and submission together. Move parsing and I/O away from the UI task. Only introduce additional scheduling when traces establish a benefit. Time-based motion resumes in the correct place after a blocked UI task. It cannot present during that block.

## Commands, editing and platforms

Bind each activation to a command, target identity, target incarnation and the relevant precondition at intent time. Revalidate at execution, including enabled state and application authority. Dispatch once. An unrelated refresh or reorder preserves a valid intent. Replacement, deletion, a changed precondition or cancellation invalidates it. A physical release must also hit the original control through current clips and overlays. Keyboard, menu, assistive technology and test actions invoke the same semantic operation directly. Never synthesize a click at the center of a rectangle for assistive activation.

Keep editor sessions keyed by document incarnation and field independently of container nodes. Preserve selection, marked text and undo through responsive reparenting and delayed acknowledgments. Reject stale echoes. Commit composition once. Keep the host's synchronous selection and marked-text answers consistent between UI updates. Use shared paragraph geometry for glyph placement, wrapping, hit testing, caret and accessibility. Run pinned Unicode segmentation, bidi and line-breaking cases and complex shaping fixtures checked against a mature shaper. Include Arabic, Indic conjuncts, mixed direction text, emoji and fallback fonts. Record provenance and licenses.

Use shared tokens and semantic controls. Respect system text scaling, contrast, keyboard focus and platform navigation. Hosts own windows, IME integration, menus, clipboard, pickers, assistive bridges and specialized native views. Exercise Linux AT-SPI, macOS accessibility and web ARIA including focus, removal and action delivery. Verify desktop and browser behavior and qualify the compact layout first on a signed iPhone with VoiceOver, keyboard and lifecycle transitions. Android and Windows each require a real host and device evidence. A successful cross-compile alone cannot qualify a platform.

## Rendering and lifetime

Keep stable geometry in local coordinates. Transfer changed chunks and a small set of sampled values. Preserve ordering, clipping, alpha, image identity, depth and effects across chunk boundaries. Associate every upload with resource and surface generations. Reuse mutable buffer ranges only after the last referencing submission retires. Exercise two outstanding frames, resize, skipped presentation and loss and recreation of the surface. Recover all required resources from known versions on the next usable frame. A superseded picture may be skipped. Ordered inputs, effects, accessibility announcements and releases must survive exactly once. Keep memory bounded by visible content, configured working set and outstanding submissions.

Replace displaced paths and update callers in the same change. The independent CPU reference renderer and fresh-evaluation test oracle remain deliberately separate. Compare the incremental result with full evaluation at the same time and interaction state, including pixels, hit results, commands, focus, selection and semantic bounds. Use existing GPU differential tests with explicit tolerances. Measure order tracking and batching costs before changing them.

`ui_test.fresh` is the fresh-evaluation oracle. It drives one retained view through changes, pointer moves, wheels and Tab, builds the same view from nothing with the same scroll offsets, focus and pointer, and compares tree, rectangles, commands, hits, semantics and pixels.

## Acceptance workload

Use the real toolkit and a reusable review inbox example. Drive 1,000 and 100,000 variable-height rows with pinned headers, a scrollbar, highlighted text, an editor and a blurred toolbar. Include an idle period, wheel and momentum through resident rows, page crossings, changes above the anchor, responsive reparenting mid-composition, reordering between press and release, a new revision and a delayed assistive action. Feed identical timed events at 60 and 120 Hz and one recorded 50 ms gap. At equal timestamps with identical measurements require agreement of motion, drawing, hits and semantic bounds. Fail on blank rows, lost edits, duplicate effects or wrong actions.

| Case | Required observation |
| --- | --- |
| Idle with caret and timers disabled | No UI frames or periodic wakeups |
| Resident scroll | Zero app view calls, shaping, layout and unchanged instance uploads |
| New rows or local edits | Work stays within changed content and dependent layout, including affected accessibility data |
| Larger paged history | Bounded mounted rows, resident resources and working memory |
| Continuous interaction | Under 1% missed refreshes and p95 input to confirmed presentation within one refresh of an equivalent native workload on the same display |

Extend the existing Interaction Lab and hirsel prof capture with window, frame, clock origin and input identity. Record queue delay, view calls, layout nodes, shaped glyphs, upload bytes, resource waits, GPU and presentation timestamps, wakeups and peak memory. Report p50, p95 and p99 with dropped, unconfirmed and delayed samples separate. Report the synthetic gap separately. Check work counters headlessly and measure latency on real displays. Publish exact build, hardware, workload, refresh rate and sample counts with any performance claim. CPU scene construction alone cannot establish input-to-display latency.
