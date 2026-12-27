import { test } from 'node:test';
import assert from 'node:assert/strict';
import { readTrace, summary, perfetto } from './timing.mjs';
import { partition, key, commit, type, move, down, up, click, wheel } from '../../ui_test/replay.mjs';
import { record } from './record.mjs';
import { mkdtemp, readFile, rm } from 'node:fs/promises';
import { tmpdir } from 'node:os';
import { join } from 'node:path';

const trace = (...frames) => ({ format: 'hirsel.frame-trace.v1', frames });
const row = (id, displayed, input = 5) =>
  [id, input ? 2 : 0, input ? 64 : 0, input, 6, 7, 8, 9, 10, 11, 12, displayed, 8, 21, 33];

test('a late or missing present is never replaced with the CPU submit time', () => {
  const frames = readTrace(trace(row(1,10005), row(2,0), row(3,10007,0)));
  assert.deepEqual(summary(frames), {
    attempted:3, submitted:3, displayed:2, inputSamples:1,
    p50:10000, p95:10000, p99:10000, max:10000
  });
  assert.equal(summary(frames.slice(1)).p95, null);
  const {traceEvents} = perfetto(frames);
  const slices = traceEvents.filter(e => e.ph === 'X');
  assert.equal(slices.length, 23);
  assert.equal(slices.find(s => s.name === 'Frame 1').dur, 10000);
  assert.ok(traceEvents.some(e => e.ph === 'M' && e.args.name === 'UI thread'));
  const present = traceEvents.filter(e => e.name === 'Presentation');
  assert.equal(present.length, 2);
  assert.equal(present[0].dur, 9993);
  assert.equal(present[0].ts, 12);
  assert.equal(present[0].args.frame, 1);
  assert.ok(slices.every(e => e.dur >= 0));
});

test('overlapping Metal presentations get separate lanes in Perfetto', () => {
  const b = row(2, 20000);
  for (let j = 3; j <= 10; j++) b[j] += 100;
  const {traceEvents} = perfetto(readTrace(trace(row(1,10000), b)));
  const ends = new Map();
  for (const e of traceEvents.filter(e => e.ph === 'X')) {
    assert.ok(e.ts >= (ends.get(e.tid) || 0));
    ends.set(e.tid, e.ts + e.dur);
  }
  assert.equal(new Set(traceEvents.filter(e => e.name === 'Presentation').map(e => e.tid)).size,2);
});

test('nearest-rank quantiles sort numerically and keep chronological order', () => {
  const frames = readTrace(trace(...Array.from({length:100}, (_,i) => row(i+1, 1015-i*10))));
  const s = summary(frames);
  assert.deepEqual([s.p50, s.p95, s.p99, s.max], [510, 960, 1000, 1010]);
  assert.equal(frames[0].latency, 1010);
});

test('reject text payloads, duplicate ids, invalid timestamps and oversized captures', () => {
  for (const bad of [null, {}, trace(), trace([1]), trace(row(1,'private')),
    trace(row(1,1.5)), trace(row(1,5_000_001)), trace(row(1,10), row(1,12)),
    trace(...Array.from({length:641}, (_,i) => row(i+1, 15)))]) {
    assert.throws(() => readTrace(bad));
  }
});

test('split a gesture stream at every poll boundary without splitting a key pair', () => {
  const steps = [key(75, 8), type('t'), commit('é'), key(27)];
  const shapes = new Set();
  for (let mask = 0; mask < 8; mask++) {
    const polls = partition(steps, mask);
    assert.deepEqual(polls.flat(), steps.flat());
    assert.ok(polls.every(p => p[0].tag !== 'EvKeyUp'));
    shapes.add(polls.map(p => p.length).join(','));
  }
  assert.equal(shapes.size,8);
});

test('replay event helpers emit named WebEvent field objects', () => {
  assert.deepEqual(key(65, 2, 0), [
    { tag: 'EvKeyDown', value: { codepoint: 0, key_code: 65, mods: 2 } },
    { tag: 'EvKeyUp', value: { key_code: 65, mods: 2 } },
  ]);
  assert.deepEqual(commit('é'), [{ tag: 'EvImeCommit', value: { text: 'é' } }]);
  assert.deepEqual(move(12, 34), [{ tag: 'EvPointerMove', value: { x: 12, y: 34 } }]);
  assert.deepEqual(down(12, 34), [{ tag: 'EvPointerDown', value: { x: 12, y: 34, button: 0, mods: 0, clicks: 1 } }]);
  assert.deepEqual(up(12, 34), [{ tag: 'EvPointerUp', value: { x: 12, y: 34, button: 0, mods: 0 } }]);
  assert.deepEqual(click(12, 34), [...move(12, 34), ...down(12, 34), ...up(12, 34)]);
  assert.deepEqual(wheel(12, 34, -20, 5), [{ tag: 'EvWheel', value: { x: 12, y: 34, dx: 5, dy: -20, mods: 0 } }]);
  for (const ev of [...key(65, 0, 65), ...commit('x'), ...click(1, 2), ...wheel(1, 2, 3)]) {
    assert.equal(Object.hasOwn(ev, 'values'), false);
    assert.equal(typeof ev.value, 'object');
  }
});

test('failed assertions still produce an inspectable run and release the machine', async () => {
  const dir = await mkdtemp(join(tmpdir(), 'studio-replay-'));
  let closed = 0;
  try {
    const result = await record({
      title:'Fixture', output:dir, images:false,
      make: async () => ({ now:0, tree:[], close:() => closed++ }),
      scenes:[{id:'one', title:'Single checkpoint', play:(_,snap) => snap('First','Key',false)}],
      matrix:async () => ({total:1, passed:1, stale:0, examples:[]})
    });
    assert.equal(result.pass,false);
    assert.equal(closed,1);
    assert.deepEqual(JSON.parse(await readFile(join(dir,'run.json'),'utf8')), result);
  } finally { await rm(dir, {recursive:true, force:true}); }
});

const metalTrace = (...frames) => ({format:'hirsel.frame-trace.v2', frames});
const metalRow = (id=1, display=60005) => [
  ...row(id,display), 25,20,30,13,16,1,10,8333,8333,1,0,0,0,6,1,1,0
];

test('Metal intervals partition submission even when the scheduled callback arrives late', () => {
  const a = metalRow(), b = metalRow(2);
  b[31] = 2;
  const frames = readTrace(metalTrace(a, b));
  const stats = summary(frames);
  assert.deepEqual(stats.metal.gpuQueue,{samples:2,p50:8,p95:8});
  assert.equal(stats.metal.gpuExecution.p50,10);
  assert.equal(stats.metal.displayWait.p50,59975);
  assert.equal(stats.metal.peakOlderDisplays,1);
  assert.equal(stats.hitch.crossedBy,'display');
  assert.equal(frames[0].intervals.reduce((sum,t)=>sum+t.duration,0),60000);
  const {traceEvents} = perfetto(frames);
  const slice = name => traceEvents.find(e=>e.ph==='X' && e.name===name);
  assert.equal(slice('GPU queue').dur,8);
  assert.equal(slice('Scheduled callback').ts,25);
  assert.equal(slice('GPU execution').dur,10);
  assert.equal(slice('Kernel scheduling').dur,3);
  assert.equal(slice('Display wait').ts,30);
  assert.equal(slice('Display hitch').args.frame,2);
  assert.equal(slice('Event routing').ts,6);
  assert.equal(slice('Dispatch').args.routing_us,1);
  assert.equal(slice('Presentation'),undefined);
  const ends = new Map();
  for (const e of traceEvents.filter(e => e.ph === 'X')) {
    assert.ok(e.ts >= (ends.get(e.tid) || 0));
    ends.set(e.tid,e.ts+e.dur);
  }
});

test('partial telemetry keeps old presentation semantics and excludes missing displays', () => {
  const a = metalRow(), b = metalRow(2,0);
  a[16] = a[17] = 0;
  b[31] = 1;
  const frames = readTrace(metalTrace(a,b));
  const s = summary(frames);
  assert.equal(s.inputSamples,1);
  assert.equal(s.metal.displayWait.samples,0);
  assert.equal(s.metal.displayWait.p50,null);
  assert.equal(s.hitch.crossedBy,'CPU');
  const events = perfetto(frames).traceEvents;
  assert.equal(events.filter(e=>e.name==='Presentation').length,1);
  assert.equal(events.filter(e=>e.name==='GPU execution').length,1);
  assert(!events.some(e=>e.name==='Display wait'));
});

test('v2 rejects mixed widths, invalid detail fields and misplaced triggers', () => {
  assert.throws(()=>readTrace(trace(metalRow())));
  assert.throws(()=>readTrace(metalTrace(metalRow(), row(2,100))));
  for (const [index,n] of [[15,5000001],[21,5000001],[28,5000001],[30,5],[31,3],[24,'text']]) {
    const bad = metalRow();
    bad[index] = n;
    assert.throws(()=>readTrace(metalTrace(bad)));
  }
  const hitch = metalRow();
  hitch[31] = 1;
  assert.throws(()=>readTrace(metalTrace(hitch, metalRow(2))));
});

test('v3 shows the actual mode of each presented frame, including synchronized resize', () => {
  const format = 'hirsel.frame-trace.v3';
  const frames = [1,2,3].map(mode=>[...metalRow(mode),mode]);
  const samples = readTrace({format,frames});
  assert.deepEqual(summary(samples).presentation,{'Standard':1,'Low latency':1,'Live resize':1});
  assert.deepEqual(perfetto(samples).traceEvents.filter(e=>e.name==='GPU execution')
    .map(e=>e.args.presentation),['Standard','Low latency','Live resize']);
  assert.throws(()=>readTrace({format,frames:[[...metalRow(),4]]}));
  assert.throws(()=>readTrace({format,frames:[metalRow()]}));
  assert.throws(()=>readTrace(metalTrace(frames[0])));
});

test('v4 separates transaction scheduling, zero-time callbacks and pending frames', () => {
  const format = 'hirsel.frame-trace.v4';
  const frames = [
    [...metalRow(1),3,18,60009,2],
    [...metalRow(2,0),3,24,50000,3],
    [...metalRow(3,0),2,0,0,1],
  ];
  const samples = readTrace({format,frames});
  const stats = summary(samples);
  assert.equal(stats.inputSamples,1);
  assert.equal(stats.results['Awaiting callback'],1);
  assert.equal(stats.results['No presentation time'],1);
  assert.deepEqual(stats.metal.transactionWait,{samples:2,p50:6,p95:12});
  const events = perfetto(samples).traceEvents.filter(e=>e.ph==='X');
  assert.equal(events.filter(e=>e.name.startsWith('Frame ')).length,1);
  assert.deepEqual(events.filter(e=>e.name==='Wait until scheduled').map(e=>e.dur),[6,12]);
  assert.equal(events.find(e=>e.name==='No presentation time').ts,50000);
  assert.equal(events.find(e=>e.name==='Presentation callback').ts,60009);
  assert.equal(events.find(e=>e.args.frame===3).args.present_result,'Awaiting callback');
  for (const [index,bad] of [[33,5000001],[34,5000001],[35,4],[35,3]]) {
    const f = [...frames[0]];
    f[index]=bad;
    assert.throws(()=>readTrace({format,frames:[f]}));
  }
  assert.throws(()=>readTrace({format,frames:[frames[0].slice(0,33)]}));
});

test('v5 names the window, the clock and the input, and says what the frames cost', () => {
  const format = 'hirsel.frame-trace.v5';
  const v5 = (id, ...cost) => [...metalRow(id),1,0,60009,2,...cost];
  const frames = [v5(1,7,1,120,4096,3,51200), v5(2,9,0,0,128,1,51300)];
  frames[1][1] = 2;
  const capture = {format,window:4,origin:9_000_000_000,frames};
  const samples = readTrace(capture);
  assert.deepEqual(summary(samples).work,
    {viewCalls:1, shapedGlyphs:120, uploadedBytes:4224, wakeups:4, peakKib:51300});
  const shown = perfetto(samples).traceEvents.find(e=>e.name==='GPU execution' && e.args.frame===2);
  assert.equal(shown.pid,4);
  assert.equal(shown.ts,9_000_000_020);
  assert.equal(shown.args.last_input,9);
  // Two inputs since number 7 cannot end at number 8.
  const lost = structuredClone(capture);
  lost.frames[1][36] = 8;
  assert.throws(()=>readTrace(lost));
  assert.throws(()=>readTrace({...capture,origin:undefined}));
  assert.throws(()=>readTrace({...capture,frames:[frames[0].slice(0,36)]}));
});

test('a run longer than the history is read whole or not at all', () => {
  const count = 700, frames = [];
  for (let id = 1; id <= count; id++) {
    // Every turn starts 20 ms after the one before, so the run lasts far over five seconds.
    const at = 20_000 * id, f = new Array(42).fill(0);
    f[0] = id;
    f[4] = at;
    f[8] = at + 300;
    f[21] = at + 310;
    f[9] = at + 9_310;
    f[10] = at + 9_400;
    f[16] = at + 9_500;
    f[17] = at + 9_500 + id;
    f[35] = 3;
    f[40] = 1;
    frames.push(f);
  }
  // Only two of them were confirmed on screen, 40 ms apart.
  for (const id of [5,7]) {
    frames[id-1][11] = 20_000 * id + 15_000;
    frames[id-1][35] = 2;
  }
  const capture = {format:'hirsel.frame-trace.v5', window:1, origin:0, run:count, alone:false, frames};
  const {run} = summary(readTrace(capture));
  assert.equal(run.mode, 'pipelined');
  assert.deepEqual(run.cpu.app, {samples:700, p50:300, p95:300, p99:300, max:300});
  assert.deepEqual(run.cpu.submit, {samples:700, p50:100, p95:100, p99:100, max:100});
  assert.equal(run.drawableWait.p50, 9_000);
  assert.deepEqual(run.gpu.execution, {samples:700, p50:350, p95:665, p99:693, max:700});
  assert.deepEqual(run.presentation.gap, {samples:1, p50:40_000, p95:40_000, p99:40_000, max:40_000});
  assert.equal(run.presentation.turnToDisplay.samples, 2);

  const broken = change => {
    const copy = structuredClone(capture);
    change(copy);
    assert.throws(() => readTrace(copy));
  };
  broken(c => c.frames.splice(300,1));
  broken(c => c.frames.pop());
  broken(c => { c.run--; c.frames.shift(); });
  broken(c => { c.frames[99][10] = 0; });
  broken(c => { c.frames[699][35] = 1; });
  broken(c => { delete c.run; });
});
