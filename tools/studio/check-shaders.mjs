import assert from 'node:assert/strict';
import { copyFile, mkdir, mkdtemp, readFile, readdir, rename, rm, writeFile } from 'node:fs/promises';
import { join } from 'node:path';
import { fileURLToPath } from 'node:url';
import { launchWebGpu, rendererInfo, reportEdits } from '../../ui_host_web/check-webgpu.mjs';
import { connect } from './shaders.mjs';

const root = fileURLToPath(new URL('../../ui_host_web/', import.meta.url));
const rounds = Number(process.env.GPU_WORKBENCH_ROUNDS ?? 0);
const undo = process.env.GPU_WORKBENCH_UNDO === '1';
if (!Number.isInteger(rounds) || rounds < 0 || rounds > 1000) throw Error('Expected 0 to 1000 Workbench edits');
const target = join(root, 'target');
await mkdir(target, { recursive: true });
const member = await mkdtemp(join(target, 'workbench-'));
const shader = name => join(member, 'web/shaders', name + '.hirsel');

async function stage() {
  await mkdir(join(member, 'web/shaders'), { recursive: true });
  for (const pass of ['scene', 'opaque', 'post']) {
    const plan = pass + '.gpu.json';
    await copyFile(join(root, plan), join(member, plan));
    const { sources } = JSON.parse(await readFile(join(member, plan)));
    for (const entry of sources) {
      const file = Array.isArray(entry) ? entry[0] : entry;
      await copyFile(join(root, file), join(member, file));
    }
  }
}

async function save(name, text) {
  const path = shader(name);
  await writeFile(path + '.new', text);
  const started = performance.now();
  await rename(path + '.new', path);
  return started;
}

async function magenta(page) {
  const image = await page.locator('#canvas').screenshot();
  return page.evaluate(async png => {
    const data = Uint8Array.from(atob(png), c => c.charCodeAt(0));
    const bitmap = await createImageBitmap(new Blob([data], { type: 'image/png' }));
    const { width, height } = bitmap;
    const ctx = new OffscreenCanvas(width, height).getContext('2d');
    ctx.drawImage(bitmap, 0, 0);
    bitmap.close();
    const rgba = ctx.getImageData(0, 0, width, height).data;
    let count = 0;
    for (let i = 0; i < rgba.length; i += 4) {
      if (rgba[i] > 250 && rgba[i + 1] < 5 && rgba[i + 2] > 250) count++;
    }
    return count;
  }, image.toString('base64'));
}

async function check(page) {
  const events = [];
  const received = new WeakMap();
  let wake;
  function report(kind, value) {
    if (kind === 'submitted') received.set(value, performance.now());
    events.push({ kind, value });
    console.log(JSON.stringify({ kind, value }));
    wake?.();
  }
  page.on('pageerror', error => report('renderer', error.message));
  const output = join(member, 'workbench.perfetto.json');
  const { done } = await connect(page, { member, report, output });
  const closed = done.then(() => Error('Preview closed'), error => error);
  async function next(kind, test = () => true) {
    let timer;
    const deadline = new Promise(resolve => {
      timer = setTimeout(() => resolve(Error('Missing ' + kind)), 45000);
    });
    try {
      for (;;) {
        const err = events.find(e => e.kind === 'renderer' || e.kind === 'trace error' || (e.kind === 'compiler' && kind !== 'compiler'));
        if (err) throw Error(JSON.stringify(err));
        const i = events.findIndex(e => e.kind === kind && test(e.value));
        if (i !== -1) return events.splice(i, 1)[0].value;
        const error = await Promise.race([closed, deadline, new Promise(resolve => { wake = resolve; })]);
        if (error) throw error;
      }
    } finally {
      clearTimeout(timer);
      wake = undefined;
    }
  }
  async function submitted({ scene }) {
    const mark = await next('submitted', e => e.pass === 'scene' && e.edition === scene.edition &&
      e.build?.artifact === scene.build.artifact && e.build.elapsedNs === scene.build.elapsedNs);
    assert.deepEqual(mark.build, scene.build);
    assert.deepEqual(mark.rebuilt, scene.rebuilt);
    assert.equal(mark.generation, scene.generation);
    assert(mark.requestedUs <= mark.compilingUs && mark.compilingUs <= mark.readyUs && mark.readyUs <= mark.submittedUs);
    assert.equal(Object.values(mark.build.phasesNs).reduce((a, b) => a + b), mark.build.elapsedNs);
    return mark;
  }

  try {
    assert.match(await page.locator('#status').textContent(), /^WebGPU \| [1-9]\d* quads/);
    const handle = await page.evaluateHandle(() => ({ canvas: document.getElementById('canvas') }));
    console.log('adapter', JSON.stringify(await rendererInfo(handle)));
    const initial = await next('ready');
    await submitted(initial);
    const before = await magenta(page);
    const source = await readFile(shader('scene'), 'utf8');
    const fill = '            fill,\n            scale,';
    const colored = source.replace(fill, fill.replace('fill', 'gpu.vec4(1.0f32, 0.0f32, 1.0f32, 1.0f32)'));
    assert.notEqual(colored, source);
    const fetches = [];
    page.on('request', request => {
      const match = /\/web\/shaders\/(post|scene|opaque)\.json$/.exec(request.url());
      if (match) fetches.push(match[1]);
    });
    await save('scene', colored);
    const edited = await next('ready');
    assert.notEqual(edited.scene.edition, initial.scene.edition);
    assert.deepEqual(Object.keys(edited), ['scene']);
    assert.deepEqual(fetches.splice(0), ['scene']);
    const mark = await submitted(edited);
    assert.deepEqual(mark.changed, ['web/shaders/scene.hirsel']);
    assert.deepEqual(mark.rebuilt, ['fragment']);
    await page.keyboard.press('Control+Alt+Shift+t');
    const capture = await next('trace');
    assert(capture.shaders > 0);
    const trace = JSON.parse(await readFile(output));
    if (process.env.STUDIO_TEST_TRACE) await copyFile(output, process.env.STUDIO_TEST_TRACE);
    const slices = trace.traceEvents.filter(e => e.args.edition === mark.edition);
    assert.deepEqual(slices.map(e => e.name), ['Fetch and validate', 'Build pipelines', 'First use']);
    assert.equal(slices[2].ts + slices[2].dur, mark.submittedUs);
    assert.equal(slices[2].args.compiler_ns, mark.build.elapsedNs);
    assert.equal(slices[2].args.gpu_cache_ns, mark.build.phasesNs.gpu_cache);
    assert.equal(slices[2].args.frame, mark.frame);
    assert.equal(slices[2].args.submission, mark.submission);
    assert.equal(slices[2].args.gpu_canvas_copy_bytes, mark.traffic.canvasCopyBytes);
    assert.equal(slices[2].args.gpu_buffer_writes, mark.traffic.writes);
    assert(mark.traffic.canvasCopyBytes > 0 && mark.traffic.writes >= 2);
    const copies = trace.traceEvents.filter(e => e.args.generation === mark.generation &&
      e.args.submission === mark.submission && e.args.gpu_texture_copies !== undefined);
    assert.equal(copies.length, 1);
    const changed = await magenta(page);
    assert(changed > before + 1000, 'The edit did not change Workbench pixels');
    // Hold a real, successfully created pipeline until the following save
    // has failed. Seeing that obsolete completion would remove the magenta.
    await page.evaluate(() => {
      const canvas = document.querySelector('#canvas');
      const { device } = canvas.getContext('webgpu').getConfiguration();
      const create = device.createRenderPipelineAsync.bind(device);
      const gate = Promise.withResolvers();
      window.delayedPipelines = [];
      window.delayedLabels = [];
      device.createRenderPipelineAsync = async spec => {
        const created = create(spec);
        window.delayedPipelines.push(created);
        window.delayedLabels.push(spec.label);
        await gate.promise;
        return created;
      };
      window.finishDelayed = async () => {
        delete device.createRenderPipelineAsync;
        gate.resolve();
        await Promise.all(window.delayedPipelines);
        await new Promise(done => requestAnimationFrame(() => requestAnimationFrame(done)));
      };
    });
    const delayed = colored.replace('1.0f32, 0.0f32, 1.0f32, 1.0f32)', '0.0f32, 1.0f32, 1.0f32, 1.0f32)');
    assert.notEqual(delayed, colored);
    await save('scene', delayed);
    await page.waitForFunction(() => window.delayedPipelines.length > 0);
    assert.deepEqual(fetches.splice(0), ['scene']);
    const broken = colored.replace('gpu.vec4(1.0f32, 0.0f32, 1.0f32, 1.0f32)', 'missing_shader_name(1.0f32)');
    assert.notEqual(broken, colored);
    await save('scene', broken);
    const error = await next('compiler');
    assert.match(JSON.stringify(error), /scene\.hirsel/);
    await page.waitForFunction(() => window.studioEdit.signal.aborted);
    const pane = page.locator('#shader-fault');
    await pane.waitFor({ state: 'visible' });
    assert.match(await pane.textContent(), /scene\.hirsel/);
    assert.equal(await pane.locator('mark').textContent(), 'missing_shader_name');
    await page.evaluate(() => window.finishDelayed());
    assert.deepEqual(await page.evaluate(() => window.delayedLabels), ['scene-blend']);
    assert(!events.some(e => e.kind === 'ready'));
    const retained = await magenta(page);
    assert(retained > before + 1000, 'The failed edit displaced the good frame');

    // Hold the frame itself. A newer refusal after preparation must still
    // prevent the pending replacement from entering the live or undo slot.
    await page.evaluate(async () => {
      const raf = window.requestAnimationFrame.bind(window);
      const reload = window.reloadShaders;
      const waiting = [];
      let paused = true;
      window.requestAnimationFrame = fn => raf(time => paused ? waiting.push(fn) : fn(time));
      window.reloadShaders = async (...args) => {
        const ready = await reload(...args);
        await new Promise(raf);
        if (!waiting.length) throw Error('Expected a pending Workbench frame after shader preparation');
        window.prepared = ready;
        return ready;
      };
      window.resumeFrames = () => {
        paused = false;
        window.requestAnimationFrame = raf;
        window.reloadShaders = reload;
        for (const fn of waiting) raf(fn);
      };
      // An animation may already have scheduled a tick with the original function.
      await new Promise(raf);
    });
    await save('scene', delayed);
    await page.waitForFunction(() => window.prepared?.scene, undefined, { polling: 20 });
    assert.deepEqual(fetches.splice(0), ['scene']);
    await save('scene', broken.replace('missing_shader_name', 'another_missing_name'));
    await next('compiler');
    await page.waitForFunction(() => window.studioEdit.signal.aborted, undefined, { polling: 20 });
    await page.evaluate(() => {
      window.resumeFrames();
      return new Promise(done => requestAnimationFrame(() => requestAnimationFrame(done)));
    });
    assert(await page.evaluate(() => window.studioEdit.signal.aborted), 'Prepared edit survived a newer failure');
    assert(!events.some(e => e.kind === 'ready'), 'An unactivated edit reached Studio');
    assert(await magenta(page) > before + 1000, 'Unactivated edit replaced the good frame');

    await save('scene', source);
    const recovered = await submitted(await next('ready'));
    assert.equal(recovered.edition, initial.scene.edition);
    assert.equal(recovered.build.artifact, initial.scene.build.artifact);
    assert.equal(recovered.build.origin, 'cache');
    assert.equal(recovered.restored, true);
    assert.deepEqual(recovered.rebuilt, []);
    assert(!Object.hasOwn(recovered.build.phasesNs, 'gpu_process'));
    assert(recovered.submission > mark.submission && recovered.generation === mark.generation);
    assert.deepEqual(fetches.splice(0), ['scene']);
    await pane.waitFor({ state: 'hidden' });
    const restored = await magenta(page);
    assert(restored < before + 1000, 'The original colors did not return');
    console.log('magenta pixels', JSON.stringify({ before, changed, retained, restored }));

    const helper = await readFile(shader('geometry'), 'utf8');
    await save('geometry', '// Move all source maps\n' + helper);
    const pair = await next('ready');
    assert.deepEqual(fetches.splice(0).sort(), ['opaque', 'post', 'scene']);
    for (const pass of ['scene', 'opaque', 'post']) {
      assert.notEqual(pair[pass].edition, initial[pass].edition);
      assert.deepEqual(pair[pass].changed, ['web/shaders/geometry.hirsel']);
      assert.deepEqual(pair[pass].rebuilt, []);
    }
    assert.equal(pair.scene.build.compiler, pair.post.build.compiler);
    assert.equal(pair.scene.build.compiler, pair.opaque.build.compiler);
    let last = await submitted(pair);
    assert(last.submission > recovered.submission);

    // Alternate colors so a stale submission fails the pixel check. The undo
    // case warms both exact compiler products before timing repeated switches.
    const samples = [];
    const nonce = Date.now();
    function distinct(i) {
      const low = (0.01 * (i + 1) / rounds).toFixed(7) + 'f32';
      const tint = i % 2 ? low + ', 1.0f32' : '1.0f32, ' + low;
      const body = colored.replace('gpu.vec4(1.0f32, 0.0f32, 1.0f32, 1.0f32)',
        'gpu.vec4(' + tint + ', 1.0f32, 1.0f32)');
      assert.notEqual(body, colored);
      return body + '\n// Workbench ' + nonce + ' edit ' + i + '\n';
    }
    for (let i = (undo && rounds) ? -2 : 0; i < rounds; i++) {
      const start = await save('scene', undo ? (i % 2 ? source : colored) : distinct(i));
      const change = await next('ready');
      const row = await submitted(change);
      assert.equal(row.generation, last.generation);
      assert(row.submission > last.submission);
      if (i >= 0) {
        assert.equal(row.build.origin, undo ? 'cache' : 'local');
        assert.equal(!!row.restored, undo);
        assert.deepEqual(row.rebuilt, undo ? [] : ['fragment']);
      }
      assert.deepEqual(row.changed, ['web/shaders/scene.hirsel']);
      assert.deepEqual(fetches.splice(0), ['scene']);
      const matched = await magenta(page);
      const complete = performance.now();
      assert.equal(matched > before + 1000, i % 2 === 0, 'Workbench did not show the current edit');
      const notice = received.get(row);
      assert(start <= notice && notice <= complete);
      if (i >= 0) samples.push({
        compilerMs: row.build.elapsedNs / 1e6,
        fetchMs: (row.compilingUs - row.requestedUs) / 1000,
        createMs: (row.readyUs - row.compilingUs) / 1000,
        readyToSubmitMs: (row.submittedUs - row.readyUs) / 1000,
        saveToNoticeMs: notice - start, saveToCaptureMs: complete - start,
        magentaPixels: matched, ...row,
      });
      last = row;
    }
    if (rounds) reportEdits(samples, ['compilerMs', 'fetchMs', 'createMs',
      'readyToSubmitMs', 'saveToNoticeMs', 'saveToCaptureMs']);
    assert(!events.some(e => e.kind === 'ready'));
  } finally {
    await page.close();
    await done;
  }
  assert.deepEqual(await readdir(join(member, 'target')), []);
}

let browser;
try {
  await stage();
  browser = await launchWebGpu();
  const page = await browser.newPage({ viewport: { width: 1024, height: 768 } });
  await check(page);
  console.log('Workbench edit, error, cache recovery, shared helper and shutdown passed');
} finally {
  await browser?.close();
  await rm(member, { recursive: true, force: true });
}
