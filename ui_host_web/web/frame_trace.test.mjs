import test from 'node:test';
import assert from 'node:assert/strict';
import { createFrameTrace } from './frame_trace.js';
import { readTrace, summary } from '../../tools/studio/timing.mjs';

const WORK = { layout_nodes: 3, painted_nodes: 2, reused_fragments: 9, view_calls: 1, shaped_glyphs: 40 };

function page() {
  let ms = 1000;
  const trace = createFrameTrace({ now: () => ms, timeOrigin: 1_700_000_000_000 });
  return {
    trace,
    at: (t) => { ms = t; },
    // A turn of the page that starts at `t`, steps for `step` ms and draws for `draw`.
    turn(t, step = 2, draw = 1, { drawn = true, consecutive = true } = {}) {
      ms = t;
      trace.begin(t, consecutive);
      ms += step;
      trace.painted(WORK, 128, 65536 * 40);
      ms += draw;
      trace.submitted(drawn);
    },
  };
}
const read = (text) => readTrace(JSON.parse(text));

test('a frame has every input since the last turn, timed from the oldest', () => {
  const { trace, turn, at } = page();
  assert.equal(trace.capture(), '');
  trace.input('EvResize', 0);
  trace.input('EvPointerMove', 1009.5);
  trace.input('EvPointerMove', 1001.25);
  trace.input('EvKeyUp', 1000.5);
  trace.input('EvPaste', 1012);
  // One that claims to be from after the turn began is an input without a time.
  trace.input('EvPointerDown', 1500);
  turn(1016);
  // A turn that draws nothing takes its input along.
  trace.input('EvPointerMove', 1020);
  trace.begin(1032, true);
  turn(1048);
  at(1100);
  const [a, b] = read(trace.capture());
  assert.deepEqual([a.inputs, a.mask, a.lastInput], [4, 2 | 4 | 64, 4]);
  assert.equal(a.origin + a.input, 1_700_000_000_000_000 + 1_001_250);
  assert.deepEqual([a.poll - a.input, a.paint - a.poll, a.commit - a.paint], [14750, 2000, 1000]);
  assert.deepEqual([b.inputs, b.input, b.lastInput, b.wakeups], [0, 0, 5, 2]);
  assert.deepEqual([a.laidOut, a.painted, a.reused, a.views, a.glyphs, a.uploaded, a.peakKib], [3, 2, 9, 1, 40, 128, 2560]);
});

test('no frame is said to have been seen, or drawn by the GPU', () => {
  const { trace, turn } = page();
  trace.input('EvKeyDown', 1001);
  turn(1016);
  turn(1032, 2, 1, { drawn: false });
  const frames = read(trace.capture());
  assert.deepEqual(frames.map((f) => [f.display, f.latency, f.gpuTimed, f.presentResult]), [[0, null, false, 4], [0, null, false, 0]]);
  const s = summary(frames);
  assert.deepEqual([s.submitted, s.displayed, s.inputSamples], [1, 0, 0]);
  // The whole of the turn is still accounted for, in the parts the page can tell apart.
  assert.deepEqual(frames[0].intervals.filter(Boolean).map((t) => [t.name, t.duration]),
    [['Event queue', 15000], ['Step', 2000], ['Upload + encode', 1000]]);
});

test('the refresh period is the shortest of the recent consecutive frames', () => {
  const { trace, turn } = page();
  for (const [t, consecutive] of [[1000, false], [1008.3, true], [1041.6, true], [1500, false]]) turn(t, 1, 1, { consecutive });
  assert.deepEqual(read(trace.capture()).map((f) => f.refresh), [0, 8300, 8300, 0]);
});

test('a hitch keeps what led to it, and writing a capture down is not one', () => {
  const { trace, turn, at } = page();
  assert.equal(trace.hitch(), '');
  turn(1016);
  trace.input('EvKeyDown', 1030);
  turn(1032, 60);
  for (let i = 0; i < 700; i++) turn(1200 + 16 * i);
  at(60_000);
  assert.equal(trace.capture(), '');
  trace.input('EvPointerDown', 60_001);
  turn(60_100);
  const frames = read(trace.hitch());
  assert.deepEqual(frames.map((f) => [f.id, f.trigger]), [[1, 0], [2, 1]]);
  assert.equal(frames[1].commit - frames[1].input, 63_000);
  // Exactly the threshold is not over it.
  turn(61_000, 49, 1);
  assert.equal(read(trace.hitch()).at(-1).id, 2);
  // The history holds 640 frames.
  at(61_100);
  for (let i = 0; i < 700; i++) turn(61_200 + 5 * i);
  assert.equal(read(trace.capture()).length, 640);
});
