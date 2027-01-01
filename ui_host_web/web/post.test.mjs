import test from 'node:test';
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { createPost } from './post.js';
import { createFrameTrace } from './frame_trace.js';

const asset = JSON.parse(readFileSync(new URL('./shaders/post.json', import.meta.url), 'utf8'));
globalThis.GPUShaderStage = { FRAGMENT: 2 };

function edit(id) {
  const pair = structuredClone(asset);
  pair.interface = 'a'.repeat(64);
  pair.edition = id.toString(16).padStart(64, '0');
  pair.vertex.source = `vertex ${id}`;
  pair.fragment.source = `fragment ${id}`;
  return pair;
}

function host(t) {
  const lost = Promise.withResolvers();
  const completions = [];
  const panels = { trims: 0, trim() { this.trims++; } };
  const gpu = {
    lost: lost.promise,
    queue: { onSubmittedWorkDone() {
      const done = Promise.withResolvers();
      completions.push(done);
      return done.promise;
    } },
    createBindGroupLayout: spec => spec,
    createPipelineLayout: spec => spec,
    pushErrorScope() {},
    popErrorScope: async () => null,
    createShaderModule: spec => ({ ...spec, getCompilationInfo: async () => ({ messages: [] }) }),
    createRenderPipelineAsync: async spec => spec,
  };
  const server = { pair: edit(0) };
  t.mock.method(globalThis, 'fetch', async () => {
    const pair = server.pair;
    return { ok: true, json: async () => pair };
  });
  return { gpu, server, lost, completions, panels, open: () => createPost(gpu, 'rgba8unorm', {}, '/post.json'),
    async start(post, id) {
      const entered = Promise.withResolvers();
      const release = Promise.withResolvers();
      gpu.createRenderPipelineAsync = async spec => {
        if (spec.label === 'post-blend') {
          entered.resolve();
          await release.promise;
        }
        return spec;
      };
      server.pair = edit(id);
      const result = post.reload().then(() => 'ready', error => error.name);
      await entered.promise;
      return { result, release: release.resolve };
    } };
}

function checkActive(post, panels, id) {
  const active = post.beginFrame(panels);
  for (const pipeline of [active.replace, active.blend]) {
    assert.equal(pipeline.vertex.module.code, `vertex ${id}`);
    assert.equal(pipeline.fragment.module.code, `fragment ${id}`);
    assert.equal(pipeline.vertex.entryPoint, asset.vertex.entry);
    assert.equal(pipeline.fragment.entryPoint, asset.fragment.entry);
  }
  assert.equal(active.first.edition, edit(id).edition);
}

test('host derives all binding numbers and word addresses from the compiled pair', async t => {
  const { open, server } = host(t);
  const fields = server.pair.fragment.fields.reverse();
  const post = await open();
  for (const [i, [name]] of fields.entries()) assert.equal(post.word[name], i);
  assert.equal(post.source.entries.find(e => e.texture).binding, fields.length - 1);
  assert.equal(post.source.entries.find(e => e.sampler).binding, fields.length - 2);
  assert.equal(post.params.entries[0].buffer.minBindingSize, fields.length * 4);
  fields[1][1] = 'f32';
  await assert.rejects(open(), /Unexpected post binding/);
});

test('all completion orders keep the newest complete edit, retiring only on swap', async t => {
  const { open, start, completions, panels } = host(t);
  const post = await open();
  let active = 0;
  const orders = [[0, 1, 2], [0, 2, 1], [1, 0, 2], [1, 2, 0], [2, 0, 1], [2, 1, 0]];
  for (const [i, order] of orders.entries()) {
    const edits = [];
    for (let k = 1; k <= 3; k++) edits.push(await start(post, i * 3 + k));
    checkActive(post, panels, active);
    assert.equal(completions.length, i);
    for (const index of order) {
      edits[index].release();
      assert.equal(await edits[index].result, index === 2 ? 'ready' : 'AbortError');
      if (index === 2) {
        assert.equal(completions.length, i);
        assert.equal(panels.trims, i);
        active = i * 3 + 3;
      }
      checkActive(post, panels, active);
    }
    assert.equal(panels.trims, i + 1);
    assert.equal(completions.length, i + 1);
  }
  for (const done of completions) done.resolve();
});

test('failed edits invalidate pending work, including same-class swaps and changed interfaces', async t => {
  const { gpu, server, open, panels, completions } = host(t);
  const post = await open();
  for (const change of [
    p => { p.interface = 'b'.repeat(64); },
    p => { p.fragment.entry = 'other'; },
    p => { p.vertex.fields.push(['src', 'Texture']); },
    p => { p.fragment.fields[2][1] = 'u32'; },
    p => { const f = p.fragment.fields; [f[2], f[3]] = [f[3], f[2]]; },
  ]) {
    server.pair = edit(1);
    await post.reload();
    assert(post.ready);
    server.pair = edit(2);
    change(server.pair);
    await assert.rejects(post.reload(), /interface changed/);
    assert(!post.ready);
    checkActive(post, panels, 0);
  }
  server.pair = edit(3);
  gpu.createRenderPipelineAsync = async spec => {
    if (spec.label === 'post-blend') throw Error('rejected blend target');
    return spec;
  };
  await assert.rejects(post.reload(), /rejected blend target/);
  checkActive(post, panels, 0);
  assert.equal(panels.trims, 0);
  assert.deepEqual(completions, []);
});

test('device loss and disposal cancel in-flight device work before publication', async t => {
  for (const loss of [true, false]) {
    const { open, start, lost } = host(t);
    const post = await open();
    const inFlight = await start(post, 1);
    if (loss) lost.resolve({ reason: 'unknown' });
    else post.close();
    inFlight.release();
    assert.equal(await inFlight.result, 'AbortError');
    assert(!post.ready);
    await assert.rejects(post.reload(), { name: 'AbortError' });
  }
});

test('device diagnostics convert UTF-16 offsets to overlapping UTF-8 ranges, leaving glue unattributed', async t => {
  const { gpu, server, open } = host(t);
  const post = await open();
  const prefix = '🚲aé ';
  const start = Buffer.byteLength(prefix);
  const site = 'web/shaders/post.hirsel:34:11 in blur -> fs_main';
  server.pair = edit(1);
  server.pair.fragment.source = prefix + 'bad;';
  server.pair.fragment.origins = [[0, start, 'earlier'], [start, start + 3, site]];
  gpu.createShaderModule = ({ label }) => ({ getCompilationInfo: async () => ({
    messages: label === server.pair.fragment.entry ? [0, 3].map(i => ({
      type: 'error', lineNum: 1, linePos: prefix.length + i + 1, offset: prefix.length + i, length: 1, message: 'invalid',
    })) : [],
  }) });
  gpu.createRenderPipelineAsync = async () => { throw Error('device error'); };
  await assert.rejects(post.reload(), error =>
    error.message.includes(site) && error.message.includes('Generated WGSL') && !error.message.includes('earlier'));
});

test('trace correlates first submission with compiler times even after a hitch leaves the ring', () => {
  let ms = 100;
  const notices = [];
  const trace = createFrameTrace({ now: () => ms, timeOrigin: 1000, onPost: event => notices.push(event) });
  const shader = { edition: edit(4).edition, interface: edit(4).interface, requested: 33, compiling: 45, ready: 85 };
  trace.begin(ms, false);
  trace.submitted(false, shader);
  trace.begin(ms, false);
  ms = 160;
  trace.submitted(true, shader);
  const capture = JSON.parse(trace.capture());
  assert.deepEqual(trace.posts, [{
    frame: 2, window: capture.window, edition: shader.edition, interface: shader.interface,
    requestedUs: 1033000, compilingUs: 1045000, readyUs: 1085000, submittedUs: 1160000,
  }]);
  assert.deepEqual(capture.frames.map(f => [f.length, f[11], f[35]]), [[42, 0, 0], [42, 0, 4]]);
  ms = 6000;
  assert.equal(trace.capture(), '');
  assert.deepEqual(trace.posts, []);
  assert.equal(JSON.parse(trace.hitch()).frames.at(-1)[0], 2);
  assert.deepEqual(trace.posts, notices);
});
