import test from 'node:test';
import assert from 'node:assert/strict';
import { createHash } from 'node:crypto';
import { createFrameTrace } from '../../ui_host_web/web/frame_trace.js';
import { readTrace, perfetto } from './timing.mjs';
import { shaderFailure, shaderFiles } from './shaders.mjs';

test('shader feedback uses captured scalar columns, even across a surrogate pair or line break', () => {
  const issue = { message: 'Unknown function', primary: {
    line: 7, column: 5, end_line: 7, end_column: 8, line_text: '🐏é bad(i)',
  }, secondary: [{ role: 'caller', site: { module: 'main.hirsel', line: 2, column: 8 } }] };
  const failed = { diagnostics: [issue] };
  assert.deepEqual(shaderFailure(failed), { message: 'Unknown function',
    before: '🐏é ', focus: 'bad', after: '(i)', notes: ['caller · main.hirsel:2:8'] });
  issue.primary.end_line++;
  assert.equal(shaderFailure(failed).focus, 'bad(i)');
  issue.primary.end_line--;
  issue.primary.column = issue.primary.end_column = 11;
  assert.equal(shaderFailure(failed).focus, '▏');
  assert.deepEqual(shaderFailure({ error: 'invalid plan' }), { message: 'invalid plan' });
});

test('returning to the active bytes clears a failure only after all passes recover', () => {
  let cleared = 0;
  const files = shaderFiles(undefined, () => cleared++);
  const a = edit('g');
  const error = { payload: { state: 'failed' } };
  files.accept('scene', ...a);
  files.finish(files.accept('post', ...a), true);
  files.accept('scene', error);
  files.accept('post', error);
  files.accept('scene', ...a);
  assert.equal(cleared, 0);
  assert.equal(files.accept('post', ...a), undefined);
  assert.equal(cleared, 1);
});

function edit(shared, local = shared) {
  const edition = shared + '/' + local;
  const data = Buffer.from(JSON.stringify({ edition, inputs: [['geometry', 'geometry', shared]] }));
  const sha256 = createHash('sha256').update(data).digest('hex');
  return [{ payload: { state: 'published', edition, sha256 } }, data];
}

for (const [first, second] of [['post', 'scene'], ['scene', 'post']]) {
  test('shared helper waits for ' + second + ' and never publishes split editions', () => {
    const files = shaderFiles();
    const a = edit('a'), b = edit('b'), c = edit('c');
    assert.equal(files.accept(first, ...a), undefined);
    assert.equal(files.read(first), undefined);
    const original = files.accept(second, ...a);
    files.finish(original, true);
    assert.equal(files.accept(first, ...b), undefined);
    assert.equal(files.accept(second, ...c), undefined);
    assert.equal(files.read(first), a[1]);
    assert.equal(files.read(second), a[1]);
    const both = files.accept(first, ...c);
    assert.equal(both[first], c[0]);
    assert.equal(both[second], c[0]);
    assert.equal(files.read(first), c[1]);
    assert.equal(files.read(second), c[1]);
    files.finish(both, true);
    assert.equal(files.accept(second, ...c), undefined);
  });
}

test('failed edits and replaced files invalidate the staged pass until it recovers', () => {
  const files = shaderFiles();
  const a = edit('g', 'a'), b = edit('g', 'b'), c = edit('g', 'c');
  files.accept('scene', ...a);
  files.finish(files.accept('post', ...a), true);
  assert.equal(files.accept('post', b[0], c[1]), undefined);
  assert.equal(files.accept('scene', ...b), undefined);
  files.accept('scene', { payload: { state: 'failed' } });
  assert.equal(files.accept('post', ...c), undefined);
  assert.equal(files.read('post'), a[1]);
  assert.equal(files.read('scene'), a[1]);
  assert.deepEqual(files.accept('scene', ...b), { post: c[0], scene: b[0] });
  assert.equal(files.read('post'), c[1]);
  assert.equal(files.read('scene'), b[1]);
});

test('a newer failure, partial helper or replaced file withdraws the outstanding candidate', () => {
  for (const reason of ['failed', 'shared', 'replaced']) {
    let count = 0;
    const files = shaderFiles(() => count++);
    const a = edit('g', 'a'), b = edit('g', 'b'), c = edit('h', 'c');
    files.accept('scene', ...a);
    assert(files.finish(files.accept('post', ...a), true));
    const old = files.accept('post', ...b);
    if (reason === 'failed') files.accept('post', { payload: { state: 'failed' } });
    if (reason === 'shared') files.accept('scene', ...c);
    if (reason === 'replaced') files.accept('post', b[0], c[1]);
    assert.equal(count, 1);
    assert.equal(files.finish(old, true), false);
    assert.equal(files.read('post'), a[1]);
    assert.equal(files.read('scene'), a[1]);
    if (reason !== 'shared') files.accept('scene', ...c);
    assert(files.finish(files.accept('post', ...c), true));
    assert.equal(files.read('post'), c[1]);
    assert.equal(count, 1);
  }
});

test('byte-identical edits keep their compiler identity', () => {
  const files = shaderFiles();
  const a = edit('g'), b = edit('g');
  a[0].payload.compiler = 'a';
  b[0].payload.compiler = 'b';
  files.accept('scene', ...a);
  files.finish(files.accept('post', ...a), true);
  const mixed = files.accept('post', ...b);
  assert(mixed);
  files.finish(mixed, false);
  assert(files.finish(files.accept('scene', ...b), true));
  assert.equal(files.accept('post', ...b), undefined);
});

test('older completions cannot replace a newer candidate or restore its failed bytes', () => {
  const files = shaderFiles();
  const a = edit('g', 'a'), b = edit('g', 'b'), c = edit('g', 'c');
  files.accept('scene', ...a);
  files.finish(files.accept('post', ...a), true);
  const old = files.accept('post', ...b);
  const last = files.accept('post', ...c);
  files.finish(old, true);
  assert.equal(files.read('post'), c[1]);
  files.finish(last, false);
  assert.equal(files.read('post'), a[1]);
  const recovered = files.accept('post', ...c);
  files.finish(recovered, true);
  files.finish(old, false);
  assert.equal(files.read('post'), c[1]);
});

test('Perfetto joins the first submission of each pass to the page clock, even after an idle gap', () => {
  let ms = 10200;
  const recorder = createFrameTrace({ now: () => ms, timeOrigin: 100000 });
  const scene = { pass: 'scene', requested: 300, compiling: 301, ready: 315, generation: 1, submission: 1,
    changed: ['geometry.hirsel'], rebuilt: ['fragment'], edition: '1'.repeat(64), interface: '2'.repeat(64),
    build: { compiler: 'a'.repeat(64), artifact: 'b'.repeat(64), elapsedNs: 500003,
      origin: 'cache', phasesNs: { gpu_capture: 400000, gpu_cache: 99003, gpu_output: 1000 } } };
  const post = { ...scene, pass: 'post', edition: '3'.repeat(64), requested: ms, compiling: ms, ready: ms,
    rebuilt: [], build: undefined };
  recorder.begin(ms, false);
  ms += 55;
  recorder.submitted(true, [scene, post]);
  for (const raw of [recorder.capture(), recorder.hitch()]) {
    const rows = readTrace(JSON.parse(raw));
    assert.deepEqual(Object.keys(JSON.parse(raw)).sort(), ['format', 'frames', 'origin', 'window']);
    assert.equal(rows[0].display, 0);
    const out = perfetto(rows, recorder.shaders);
    const slices = out.traceEvents.filter(e => e.args.edition);
    assert.deepEqual(slices.map(e => e.name), ['Fetch and validate', 'Build pipelines', 'First use',
      'Fetch and validate', 'Reuse pipelines', 'First use']);
    assert.equal(slices[0].ts, 100300000);
    assert.equal(slices[1].dur, 14000);
    assert.equal(slices[2].ts + slices[2].dur, rows[0].origin + rows[0].commit);
    assert.equal(slices[2].args.compiler_ns, 500003);
    assert.equal(slices[2].args.gpu_cache_ns, 99003);
    assert.equal(slices[2].args.gpu_emit_ns, undefined);
    assert.equal(slices[3].args.compiler_ns, undefined);
    assert.notEqual(slices[3].tid, slices[0].tid);
    assert(!out.traceEvents.some(e => e.name === 'GPU execution' || e.name === 'Presentation'));
    const [mark] = recorder.shaders;
    const restored = perfetto(rows, [{ ...mark, rebuilt: [], restored: true }]);
    assert.equal(restored.traceEvents.filter(e => e.name === 'Restore pipelines').length, 1);
    for (const patch of [{ frame: 2 }, { window: mark.window + 1 }, { generation: 0 },
      { submittedUs: mark.submittedUs - 1 }, { readyUs: mark.compilingUs - 1 }, { submission: 0 }]) {
      assert.throws(() => perfetto(rows, [{ ...mark, ...patch }]), /does not match/);
    }
    assert.throws(() => perfetto(rows, [mark, mark]), /does not match/);
  }
});
