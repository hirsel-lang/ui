import test from 'node:test';
import { createHash } from 'node:crypto';
import { createShaders, shaderLocation, validatePair } from './shader.js';
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { postShader } from './post.js';
import { createFrameTrace } from './frame_trace.js';
import { createWebGpuRenderer } from './renderer_webgpu.js';
import { createPresenter } from './presenter.js';

const asset = JSON.parse(readFileSync(new URL('./shaders/post.json', import.meta.url), 'utf8'));
globalThis.GPUShaderStage = { FRAGMENT: 2 };

function edit(id) {
  const pair = structuredClone(asset);
  pair.vertex.origins = [];
  pair.fragment.origins = [];
  pair.edition = id.toString(16).padStart(64, '0');
  pair.vertex.source = `vertex ${id}`;
  pair.fragment.source = `fragment ${id}`;
  return pair;
}

function resign(pair) {
  const shape = ({ entry, fields, ports, uses, push_bytes }) => JSON.stringify({ entry, fields, ports, uses, push_bytes });
  pair.interface = createHash('sha256').update([pair.product, shape(pair.vertex), shape(pair.fragment)].join('\n')).digest('hex');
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
  const server = { pair: edit(0), scene: edit(0) };
  t.mock.method(globalThis, 'fetch', async url => {
    const pair = url.endsWith('/scene.json') ? server.scene : url.endsWith('/opaque.json') ? server.opaque : server.pair;
    return { ok: true, json: async () => structuredClone(pair), arrayBuffer: async () => Buffer.from(JSON.stringify(pair)) };
  });
  return { gpu, server, lost, completions, panels, open: (both = false) => {
      const spec = postShader('rgba8unorm', {});
      return createShaders(gpu, '', both ? { scene: spec, post: spec } : { post: spec });
    },
    async start(post, id, signal) {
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
      const result = post.reload(undefined, signal).then(() => 'ready', error => error.name);
      await entered.promise;
      return { result, release: release.resolve };
    } };
}

function checkActive(post, panels, id) {
  const active = post.beginFrame(panels).post;
  for (const pipeline of [active.pipelines.replace, active.pipelines.blend]) {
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
  server.pair.fragment.uses = [[fields.length - 2, 'sampler'], [fields.length - 1, 'sample']];
  resign(server.pair);
  const { post } = (await open()).bindings;
  for (const [i, [name]] of fields.entries()) assert.equal(post.word[name], i);
  assert.equal(post.source.entries.find(e => e.texture).binding, fields.length - 1);
  assert.equal(post.source.entries.find(e => e.sampler).binding, fields.length - 2);
  assert.equal(post.params.entries[0].buffer.minBindingSize, fields.length * 4);
  fields[1][0] = 'wrong';
  resign(server.pair);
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

test('compiler cancellation discards in-flight and prepared edits without disturbing newer work', async t => {
  const { open, start, completions, panels } = host(t);
  const post = await open();
  const older = new AbortController();
  const slow = await start(post, 1, older.signal);
  older.abort();
  slow.release();
  assert.equal(await slow.result, 'AbortError');
  assert(!post.ready);
  checkActive(post, panels, 0);
  const compiled = new AbortController();
  const pending = await start(post, 2, compiled.signal);
  pending.release();
  assert.equal(await pending.result, 'ready');
  assert(post.ready);
  compiled.abort();
  assert(!post.ready);
  checkActive(post, panels, 0);
  const superseded = new AbortController();
  const stale = await start(post, 3, superseded.signal);
  const current = await start(post, 4);
  current.release();
  assert.equal(await current.result, 'ready');
  superseded.abort();
  stale.release();
  assert.equal(await stale.result, 'AbortError');
  await assert.rejects(post.reload(undefined, compiled.signal), { name: 'AbortError' });
  assert(post.ready);
  assert.equal(completions.length, 0);
  checkActive(post, panels, 4);
  assert.equal(completions.length, 1);
  assert.equal(panels.trims, 1);
});

test('each prepared edit confirms selection once, independently of first use', async t => {
  const { open, panels, server, lost } = host(t);
  for (const action of ['cancel', 'supersede', 'close', 'swap', 'loss']) {
    server.pair = edit(0);
    const shaders = await open();
    const results = [];
    const confirm = live => results.push(live);
    await shaders.reload(undefined, undefined, confirm);
    assert.deepEqual(results, [true], 'already active');
    results.length = 0;
    const controller = new AbortController();
    server.pair = edit(1);
    await shaders.reload(undefined, controller.signal, confirm);
    assert(shaders.ready);
    assert.deepEqual(results, [], 'still awaiting a frame');
    switch (action) {
      case 'swap':
        checkActive(shaders, panels, 1);
        checkActive(shaders, panels, 1);
        break;
      case 'cancel':
        controller.abort();
        checkActive(shaders, panels, 0);
        break;
      case 'supersede':
        server.pair = edit(2);
        await shaders.reload(undefined, undefined, selected => assert.equal(selected, true));
        checkActive(shaders, panels, 2);
        break;
      case 'loss':
        lost.resolve();
        await lost.promise;
        break;
      case 'close':
        shaders.close();
    }
    assert.deepEqual(results, [action === 'swap'], action);
    controller.abort();
    shaders.close();
    assert.deepEqual(results, [action === 'swap'], 'no late or duplicate acknowledgement');
  }
});

test('failed edits invalidate pending work, including same-class swaps and changed interfaces', async t => {
  const { gpu, server, open, panels, completions } = host(t);
  const post = await open();
  for (const change of [
    p => { p.interface = 'b'.repeat(64); },
    p => {
      const { entry, frames } = p.fragment;
      p.fragment.entry = 'other';
      for (const row of frames) row[0] = 'other' + row[0].slice(entry.length);
    },
    p => { p.vertex.fields.push(['src', 'Texture']); p.vertex.push_bytes = 4; resign(p); },
    p => { p.fragment.fields[2][1] = 'u32'; },
    p => { const f = p.fragment.fields; [f[2], f[3]] = [f[3], f[2]]; },
  ]) {
    server.pair = edit(1);
    await post.reload();
    assert(post.ready);
    server.pair = edit(2);
    change(server.pair);
    await assert.rejects(post.reload(), /interface (changed|digest mismatch)/);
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
  const site = 'fs_main -> geometry.blur at web/shaders/geometry.hirsel:34:11';
  server.pair = edit(1);
  server.pair.fragment.source = prefix + 'bad;';
  const fragment = server.pair.fragment;
  fragment.frames = [['fs_main', null, [0, 0, 7, 1, 1], null],
    ['fs_main -> geometry.blur', 0, [1, 10, 14, 2, 1], [0, 60, 75, 4, 12]]];
  fragment.sites = [[0, 0, 5, 6, 2, 2, true], [1, 1, 240, 245, 34, 11, false]];
  fragment.origins = [[0, start, 0], [start, start + 3, 1]];
  const mapped = shaderLocation(fragment, server.pair.inputs, { offset: prefix.length, length: 0, lineNum: 1 });
  assert.equal(mapped.start, 240);
  assert.equal(mapped.end, 245);
  assert.equal(mapped.calls[0].call.start, 60);
  assert.equal(mapped.calls[0].declaration.start, 10);
  assert.equal(mapped.calls[1].call, null);
  for (const [offset, length, lineNum, linePos] of [
    [0, 2, 0, 1], [0, 2, 1, 0], [1, 1, 1, 2], [0, 1, 1, 1], [prefix.length, 5, 1, prefix.length + 1],
  ]) {
    assert.equal(shaderLocation(fragment, server.pair.inputs, { offset, length, lineNum, linePos }), null);
  }
  gpu.createShaderModule = ({ label }) => ({ getCompilationInfo: async () => ({
    messages: label === server.pair.fragment.entry ? [0, 3].map(i => ({
      type: 'error', lineNum: 1, linePos: prefix.length + i + 1, offset: prefix.length + i, length: 1, message: 'invalid',
    })) : [],
  }) });
  gpu.createRenderPipelineAsync = async () => { throw Error('device error'); };
  await assert.rejects(post.reload(), error =>
    error.message.includes(site) && error.message.includes('Generated WGSL') && error.message.includes('called from web/shaders/post.hirsel:4:12'));
});

test('trace correlates first submission with compiler times even after a hitch leaves the ring', () => {
  let ms = 100;
  const notices = [];
  const trace = createFrameTrace({ now: () => ms, timeOrigin: 1000, onShader: event => notices.push(event) });
  const shader = { edition: edit(4).edition, interface: edit(4).interface, requested: 33, compiling: 45, ready: 85 };
  trace.begin(ms, false);
  trace.submitted(false, [shader]);
  trace.begin(ms, false);
  ms = 160;
  trace.submitted(true, [shader]);
  const capture = JSON.parse(trace.capture());
  assert.deepEqual(trace.shaders, [{
    frame: 2, window: capture.window, edition: shader.edition, interface: shader.interface,
    requestedUs: 1033000, compilingUs: 1045000, readyUs: 1085000, submittedUs: 1160000,
  }]);
  assert.deepEqual(capture.frames.map(f => [f.length, f[11], f[35]]), [[42, 0, 0], [42, 0, 4]]);
  ms = 6000;
  assert.equal(trace.capture(), '');
  assert.deepEqual(trace.shaders, []);
  assert.equal(JSON.parse(trace.hitch()).frames.at(-1)[0], 2);
  assert.deepEqual(trace.shaders, notices);
});

test('refuse missing and stale interface metadata before touching the device', async () => {
  assert.equal(await validatePair(asset), asset.interface);
  for (const change of [
    p => { delete p.edition; },
    p => { delete p.inputs; },
    p => { p.inputs.length = 0; },
    p => { p.inputs[0][2] = 'stale'; },
    p => { p.inputs.push(p.inputs[0]); },
    p => { delete p.interface; },
    p => { p.vertex.ports[0][3] = 4; },
    p => { p.fragment.fields[0][1] = 'Sampler'; },
    p => { p.fragment.uses[0][1] = 'atomic'; },
    p => { p.fragment.uses[0][0] = 65535; },
    p => { p.fragment.push_bytes--; },
    p => { p.product = 'web-immediate'; },
    p => { p.vertex.origins[0][1] = 9999999; },
    p => { p.fragment.origins[1][0] = 0; },
    p => { p.fragment.origins = [[0, 1, 0]]; p.fragment.source = '🌸'; },
    p => { p.fragment.origins[0][2] = p.fragment.sites.length; },
    p => { p.fragment.sites[0][0] = p.fragment.frames.length; },
    p => { p.fragment.sites[0][1] = p.inputs.length; },
    p => { p.fragment.sites[0][4] = 0; },
    p => { p.fragment.sites[0][6] = 1; },
    p => { p.fragment.frames[1][1] = 1; },
    p => { p.fragment.frames[0][0] = 'other'; },
    p => { p.fragment.frames.find(([, parent]) => parent > 0)[1] = 0; },
    p => { p.fragment.frames[1][3] = null; },
    p => { p.fragment.frames[0][2][2] = p.fragment.frames[0][2][1]; },
    p => { delete p.fragment.sites; },
    p => { delete p.vertex.frames; },
    p => { p.fragment.fields[2][0] = p.fragment.fields[3][0]; },
  ]) {
    const pair = structuredClone(asset);
    change(pair);
    await assert.rejects(validatePair(pair), /WebGPU/);
  }
  assert(asset.fragment.frames.some(([stack]) => stack.endsWith('geometry.rounded_box')));
});

test('accept the exact compiler event through the first submitted frame and reject superseded files', async t => {
  const { open, server, panels } = host(t);
  const post = await open();
  server.pair = edit(2);
  const sha256 = createHash('sha256').update(JSON.stringify(server.pair)).digest('hex');
  const compiler = 'a'.repeat(64);
  const phasesNs = { gpu_capture: 100, gpu_cache: 200, gpu_output: 45, gpu_emit: 2000000, gpu_process: 400000 };
  const event = { v: 2, kind: 'event', subject: { kind: 'dev', gpu: 'post.gpu.json' },
    payload: { state: 'published', edition: server.pair.edition, origin: 'local', sha256, compiler,
      elapsed_ns: 2400345, phases_ns: { ...phasesNs } } };
  const reading = post.reload({ post: event });
  event.payload.phases_ns.gpu_emit = -1;
  event.payload.sha256 = 'f'.repeat(64);
  const { post: upload } = await reading;
  assert.deepEqual(upload.build, { artifact: sha256, compiler, origin: 'local', elapsedNs: 2400345, phasesNs });
  assert(Object.isFrozen(upload.build.phasesNs));
  const notice = post.submitted(false, post.beginFrame(panels).post);
  const trace = createFrameTrace();
  trace.begin(performance.now(), false);
  trace.submitted(true, notice);
  trace.capture();
  assert.deepEqual(trace.shaders[0].build, upload.build);
  assert.equal(trace.shaders[0].edition, event.payload.edition);
  await assert.rejects(post.reload({ post: event }), /compiler phases/);
  event.payload.phases_ns = phasesNs;
  event.payload.sha256 = sha256;
  await assert.rejects(post.reload({ post: { ...event, payload: { ...event.payload, state: 'failed' } } }), /published/);
  await assert.rejects(post.reload({ post: { ...event, payload: { ...event.payload, edition: edit(3).edition } } }), /edition changed/);
  server.pair = edit(4);
  await assert.rejects(post.reload({ post: event }), /artifact changed/);
  assert(!post.ready);
  assert.equal(post.beginFrame(panels).post.edition, edit(2).edition);
});

function cachedEdit(server, name, pin) {
  const pair = name === 'scene' ? server.scene : server.pair;
  return { v: 2, kind: 'event', subject: { kind: 'dev', gpu: name + '.gpu.json' },
    payload: { state: 'published', edition: pair.edition, origin: 'cache',
      sha256: createHash('sha256').update(JSON.stringify(pair)).digest('hex'),
      compiler: pin.repeat(64), elapsed_ns: 15000,
      phases_ns: { gpu_capture: 3000, gpu_cache: 8000, gpu_output: 4000 } } };
}

test('complete edit sets reuse only active, verified sibling artifacts', async t => {
  const { open, server, panels } = host(t);
  const shaders = await open(true);
  const pair = () => ({ scene: cachedEdit(server, 'scene', 'a'), post: cachedEdit(server, 'post', 'a') });
  const calls = globalThis.fetch.mock;
  const paths = () => calls.calls.map(c => c.arguments[0]).sort();
  await shaders.reload(pair());
  const first = shaders.beginFrame(panels);
  assert.equal(shaders.submitted(first.scene, first.post).length, 2);
  calls.resetCalls();
  server.pair = edit(2);
  const onlyPost = await shaders.reload(pair());
  assert.deepEqual(Object.keys(onlyPost), ['post']);
  assert.deepEqual(paths(), ['/post.json']);
  // A second pass changes before the first edit is ever submitted. Both are needed.
  calls.resetCalls();
  server.scene = edit(3);
  const combined = await shaders.reload(pair());
  assert.deepEqual(Object.keys(combined).sort(), ['post', 'scene']);
  assert.deepEqual(paths(), ['/post.json', '/scene.json']);
  const next = shaders.beginFrame(panels);
  assert.equal(next.post.edition, server.pair.edition);
  assert.equal(next.scene.edition, server.scene.edition);
  assert.equal(shaders.submitted(next.scene, next.post).length, 2);
  // A changed source map alone invalidates the artifact even if WGSL is identical.
  calls.resetCalls();
  server.scene.fragment.frames[0][2][3]++;
  const remapped = await shaders.reload(pair());
  assert.deepEqual(paths(), ['/scene.json']);
  assert.deepEqual(remapped.scene.rebuilt, []);
  const mapped = shaders.beginFrame(panels);
  assert.equal(shaders.submitted(mapped.scene, mapped.post).length, 1);
  // A shared helper must agree even if its sibling was retained and never fetched.
  server.pair.inputs[1][2] = 'f'.repeat(64);
  await assert.rejects(shaders.reload(pair()), /Mixed shader sources.*geometry/);
  assert.equal(shaders.beginFrame(panels), mapped);
});

test('a partial edit must match the compiler of a retained pass after first use', async t => {
  const { open, server, panels } = host(t);
  const shaders = await open(true);
  const event = (name, pin) => cachedEdit(server, name, pin);
  await shaders.reload({ scene: event('scene', 'a'), post: event('post', 'a') });
  const a = shaders.beginFrame(panels);
  assert.equal(shaders.submitted(a.scene, a.post).length, 2);
  server.pair = edit(2);
  await assert.rejects(shaders.reload({ post: event('post', 'b') }), /Mixed GPU compiler/);
  assert.equal(shaders.beginFrame(panels), a);
  const next = await shaders.reload({ scene: event('scene', 'b'), post: event('post', 'b') });
  assert.deepEqual(next.scene.rebuilt, []);
  const b = shaders.beginFrame(panels);
  const notices = shaders.submitted(b.scene, b.post);
  assert.equal(notices.length, 2);
  assert(notices.every(e => e.build.compiler === 'b'.repeat(64)));
  await assert.rejects(shaders.reload({ scene: event('scene', 'a') }), /Mixed GPU compiler/);
  assert.equal(shaders.beginFrame(panels), b);
});

test('one frame sees a coherent set of helpers, even on a partial event or device rejection', async t => {
  const { server, gpu, open, panels, completions } = host(t);
  const shaders = await open(true);
  const before = shaders.beginFrame(panels);
  assert.equal(shaders.submitted(before.scene, null)[0].pass, 'scene');
  assert.equal(shaders.submitted(false, before.post)[0].submission, 2);
  assert.equal(shaders.submitted(before.scene, before.post), undefined);
  const next = edit(1);
  next.inputs[1][2] = 'f'.repeat(64);
  server.pair = next;
  const event = { v: 2, kind: 'event', subject: { kind: 'dev', gpu: 'post.gpu.json' },
    payload: { state: 'published', edition: next.edition, origin: 'cache',
      sha256: createHash('sha256').update(JSON.stringify(next)).digest('hex'), elapsed_ns: 15000,
      compiler: 'a'.repeat(64), phases_ns: { gpu_capture: 3000, gpu_cache: 8000, gpu_output: 4000 } } };
  const extra = structuredClone(event);
  extra.payload.phases_ns.gpu_decode = 0;
  await assert.rejects(shaders.reload({ post: extra }), /compiler phases/);
  const other = structuredClone(event);
  other.subject.gpu = 'scene.gpu.json';
  other.payload.compiler = 'b'.repeat(64);
  await assert.rejects(shaders.reload({ scene: other, post: event }), /Mixed GPU compiler/);
  await assert.rejects(shaders.reload({ scene: event }), /published GPU edit for scene/);
  await assert.rejects(shaders.reload({ post: event }), /Mixed shader sources.*geometry/);
  await assert.rejects(shaders.reload(), /Mixed shader sources.*geometry/);
  assert.equal(shaders.beginFrame(panels), before);
  server.scene = structuredClone(next);
  server.scene.fragment.source = 'bad fragment';
  const create = gpu.createRenderPipelineAsync;
  gpu.createRenderPipelineAsync = async spec => {
    if (spec.fragment.module.code === 'bad fragment') throw Error('rejected');
    return spec;
  };
  await assert.rejects(shaders.reload(), /rejected/);
  assert.equal(shaders.beginFrame(panels), before);
  assert.equal(panels.trims, 0);
  assert.equal(completions.length, 0);
  gpu.createRenderPipelineAsync = create;
  server.scene.fragment.source = 'repaired';
  await shaders.reload();
  const after = shaders.beginFrame(panels);
  assert.equal(after.scene.edition, next.edition);
  assert.equal(after.post.edition, next.edition);
  const [scene, post] = shaders.submitted(after.scene, after.post);
  assert.equal(scene.submission, 4);
  assert.equal(scene.submission, post.submission);
  assert.equal(scene.generation, post.generation);
  assert.deepEqual(scene.changed, ['web/shaders/geometry.hirsel']);
  assert.equal(completions.length, 1);
  assert.equal(panels.trims, 1);
  completions[0].resolve();
});

test('only changed modules rebuild, metadata edits reuse the pipelines and preserve the panel cache', async t => {
  const { gpu, server, open, panels, completions } = host(t);
  const module = t.mock.method(gpu, 'createShaderModule');
  const pipeline = t.mock.method(gpu, 'createRenderPipelineAsync');
  const shaders = await open();
  const before = shaders.beginFrame(panels).post;
  shaders.submitted(false, before);
  server.pair = edit(1);
  server.pair.vertex.source = 'vertex 0';
  const { post: body } = await shaders.reload();
  assert.deepEqual(body.rebuilt, ['fragment']);
  const after = shaders.beginFrame(panels).post;
  assert.equal(module.mock.callCount(), 3);
  assert.equal(pipeline.mock.callCount(), 4);
  assert.equal(before.modules.vertex.module, after.modules.vertex.module);
  server.pair.edition = edit(2).edition;
  server.pair.inputs[0][2] = 'd'.repeat(64);
  const { post: comment } = await shaders.reload();
  assert.deepEqual(comment.rebuilt, []);
  assert.deepEqual(comment.changed, ['web/shaders/post.hirsel']);
  const same = shaders.beginFrame(panels).post;
  assert.equal(same.pipelines, after.pipelines);
  assert.equal(shaders.submitted(null, same)[0].edition, edit(2).edition);
  await shaders.reload();
  assert.equal(shaders.ready, false);
  assert.equal(module.mock.callCount(), 3);
  assert.equal(pipeline.mock.callCount(), 4);
  assert.equal(completions.length, 1);
  assert.equal(panels.trims, 1);
  completions[0].resolve();
});

test('undo restores the most recent activated pipelines while keeping the new edition and inputs', async t => {
  const { open, server, gpu, panels, completions } = host(t);
  const module = t.mock.method(gpu, 'createShaderModule');
  const pipe = t.mock.method(gpu, 'createRenderPipelineAsync');
  const shaders = await open();
  const original = shaders.beginFrame(panels).post;
  shaders.submitted(null, original);
  server.pair = edit(1);
  await shaders.reload();
  const edited = shaders.beginFrame(panels).post;
  const submitted = shaders.submitted(null, edited)[0];
  completions[0].resolve();

  server.pair.edition = edit(2).edition; // A metadata-only edit must not evict the earlier program.
  await shaders.reload();
  const mapped = shaders.beginFrame(panels).post;
  assert.equal(edited.pipelines, mapped.pipelines);
  shaders.submitted(null, mapped);
  server.pair = edit(0);
  server.pair.edition = edit(3).edition;
  server.pair.inputs[0][2] = 'f'.repeat(64);
  const receipt = cachedEdit(server, 'post', 'b');
  const wrong = structuredClone(receipt);
  wrong.payload.sha256 = 'a'.repeat(64);
  await assert.rejects(shaders.reload({ post: wrong }), /artifact changed/);
  assert(!shaders.ready);
  const editSignal = new AbortController();
  await shaders.reload({ post: receipt }, editSignal.signal);
  editSignal.abort();
  assert.equal(shaders.beginFrame(panels).post, mapped);
  const { post } = await shaders.reload({ post: receipt });
  assert.equal(post.restored, true);
  assert.deepEqual(post.changed, [server.pair.inputs[0][0]]);
  assert.deepEqual(post.rebuilt, []);
  const restored = shaders.beginFrame(panels).post;
  assert.equal(restored.pipelines, original.pipelines);
  assert.equal(restored.modules, original.modules);
  assert.equal(restored.inputs[0][2], 'f'.repeat(64));
  const [notice] = shaders.submitted(null, restored);
  assert.equal(notice.edition, edit(3).edition);
  assert.equal(notice.build.artifact, receipt.payload.sha256);
  assert.equal(notice.restored, true);
  assert(notice.submission > submitted.submission);
  assert.equal(module.mock.callCount(), 4);
  assert.equal(pipe.mock.callCount(), 4);
  assert.equal(panels.trims, 2);
  assert.equal(completions.length, 2);
  completions[1].resolve();
});

test('each pass holds one previous program per device and never restores a superseded candidate', async t => {
  const { open, server, gpu, panels, completions } = host(t);
  const pipe = t.mock.method(gpu, 'createRenderPipelineAsync');
  const shaders = await open();
  const original = shaders.beginFrame(panels).post;
  async function activate(n) {
    server.pair = edit(n);
    const { post } = await shaders.reload();
    assert.deepEqual(post.rebuilt, ['vertex', 'fragment']);
    return shaders.beginFrame(panels).post;
  }
  server.pair = edit(3);
  await shaders.reload();
  await activate(1);
  await activate(3); // Never activated the first candidate.
  const second = await activate(0); // Evicted by the next real swap.
  assert.notEqual(second.pipelines, original.pipelines);
  assert.equal(pipe.mock.callCount(), 10);
  shaders.close();
  const replacement = await open();
  assert.notEqual(replacement.beginFrame(panels).post.pipelines, second.pipelines);
  assert.equal(pipe.mock.callCount(), 12);
  for (const done of completions) done.resolve();
});

test('getCurrentTexture loss withdraws pending edits and survives a replacement lost before adoption', async t => {
  const { gpu, server, lost } = host(t);
  for (const pass of ['scene', 'opaque']) {
    server[pass] = JSON.parse(readFileSync(new URL('./shaders/' + pass + '.json', import.meta.url)));
  }
  const noop = () => {};
  const resource = spec => ({ ...spec, createView: noop, destroy: noop });
  let destroyed = 0, unconfigured = 0, submitted = 0, opened = 0;
  let acquireError, submitError;
  Object.assign(gpu, {
    limits: { minStorageBufferOffsetAlignment: 256 },
    destroy() { destroyed++; },
    createBuffer: resource, createBindGroup: resource, createSampler: resource, createTexture: resource,
    createCommandEncoder: () => ({
      beginRenderPass: () => ({ setPipeline: noop, setBindGroup: noop, draw: noop, end: noop }),
      copyTextureToTexture: noop, finish: noop,
    }),
  });
  gpu.queue.writeBuffer = noop;
  gpu.queue.submit = () => {
    if (submitError) throw submitError;
    submitted++;
  };
  const ctx = {
    configure: noop, unconfigure() { unconfigured++; },
    getCurrentTexture() {
      if (acquireError) throw acquireError;
      return { width: 16, height: 8 };
    },
  };
  globalThis.GPUShaderStage.VERTEX = 1;
  globalThis.GPUTextureUsage = { RENDER_ATTACHMENT: 1, COPY_DST: 2, TEXTURE_BINDING: 4, COPY_SRC: 8 };
  globalThis.GPUBufferUsage = { STORAGE: 1, COPY_DST: 2 };
  let device = gpu;
  navigator.gpu = { getPreferredCanvasFormat: () => 'rgba8unorm', requestAdapter: () => ({ requestDevice: () => device }) };
  t.after(() => {
    delete globalThis.GPUShaderStage.VERTEX;
    delete globalThis.GPUTextureUsage;
    delete globalThis.GPUBufferUsage;
    delete navigator.gpu;
  });
  const canvas = Object.assign(new EventTarget(), { getContext: () => ctx });
  const controller = new AbortController();
  t.after(() => controller.abort());
  const retry = Promise.withResolvers();
  let replacement, redrawn = 0;
  const presenter = await createPresenter({
    canvas, signal: controller.signal, size: () => [16, 8], sleep: () => retry.promise,
    webGpu() {
      if (++opened === 1) return createWebGpuRenderer(canvas, '', controller.signal);
      if (opened === 2) return replacement;
      return { backend: 'WebGPU', render() { redrawn++; } };
    },
    webGl2: () => assert.fail('Unexpected fallback'),
  });
  const frame = {
    rendered: true, width: 16, height: 8, scale: 1, bg_r: 0, bg_g: 0, bg_b: 0,
    instance_count: 1, instance_runs_le: new Uint32Array([0, 1]), instances_le: new Uint8Array(128),
    outlines_offset_words: 0, outlines_le: new Uint8Array(), images_runs_le: new Uint8Array(), images_le: new Uint8Array(),
  };
  const calls = [];
  const trace = { submitted: (...args) => calls.push(args) };
  assert.equal(presenter.present(frame, trace), true);
  assert.deepEqual(calls[0][1].map(m => m.pass), ['scene', 'opaque']);
  acquireError = new TypeError('unexpected canvas bug');
  assert.throws(() => presenter.present(frame, trace), e => e === acquireError);
  acquireError = null;
  submitError = new DOMException('unrelated queue error', 'InvalidStateError');
  assert.throws(() => presenter.present(frame, trace), e => e === submitError);
  submitError = null;
  const selected = [];
  server.scene.edition = 'f'.repeat(64);
  await presenter.reloadShaders(undefined, undefined, active => selected.push(active));
  acquireError = new DOMException('canvas unconfigured', 'InvalidStateError');
  assert.equal(presenter.present({ rendered: false }, trace), false);
  assert.deepEqual(calls.slice(1), [[false]]);
  assert.deepEqual(selected, [false]);
  assert.equal(submitted, 1);
  assert.equal(destroyed, 1);
  assert.equal(unconfigured, 1);
  await assert.rejects(presenter.reloadShaders(), /requires an active WebGPU renderer/);
  // The replacement's shader manager can observe loss before the presenter
  // has even attached its own lost callback. Canvas acquisition still succeeds.
  const early = Promise.withResolvers();
  device = { ...gpu, lost: early.promise };
  acquireError = null;
  replacement = await createWebGpuRenderer(canvas, '', controller.signal);
  early.resolve({ reason: 'unknown' });
  await early.promise;
  retry.resolve();
  await new Promise(resolve => setImmediate(resolve));
  assert.equal(redrawn, 1);
  lost.resolve({ reason: 'destroyed' });
  await new Promise(resolve => setImmediate(resolve));
  assert.equal(opened, 3);
  assert.equal(destroyed, 2);
  assert.equal(unconfigured, 2);
  assert.equal(submitted, 1);
  assert.equal(presenter.backend, 'WebGPU');
});
