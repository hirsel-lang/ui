import assert from 'node:assert/strict';
import { watchShader } from './watch-shaders.mjs';
import { createHash } from 'node:crypto';
import { copyFile, mkdir, mkdtemp, readFile, rename, rm, writeFile } from 'node:fs/promises';
import { join } from 'node:path';
import { launchWebGpu, rendererInfo, reportEdits } from './check-webgpu.mjs';
import { brushes } from './scene-cases.mjs';
import { W, H, cases, charts, scene, reference } from './post-cases.mjs';

const web = new URL('./web/', import.meta.url);
const digest = data => createHash('sha256').update(data).digest('hex');
const source = name => `web/shaders/${name}.hirsel`;
const plans = ['post', 'scene', 'opaque'];
const artifacts = {};
const watchers = {};
const target = new URL('../target/', web);
const dir = await mkdir(target, { recursive: true }).then(() => mkdtemp(new URL('check-post-', target)));
const input = name => join(dir, source(name));

function watch(name) {
  const plan = `${name}.gpu.json`;
  const watcher = watchShader(dir, name, name + '.json');
  return {
    async read(state = 'published') {
      let timer;
      try {
        const event = await Promise.race([watcher.read(), new Promise((_, reject) => {
          timer = setTimeout(() => reject(Error(`No GPU event for ${plan}`)), 30000);
        })]);
        assert.equal(event.payload.state, state, JSON.stringify(event));
        const data = await watcher.bytes();
        if (state === 'published') {
          assert.equal(digest(data), event.payload.sha256);
          assert.equal(JSON.parse(data).edition, event.payload.edition);
          artifacts[name] = data;
        } else {
          assert(data.equals(artifacts[name]), 'A failed build replaced the previous edition');
        }
        return event;
      } finally {
        clearTimeout(timer);
      }
    },
    stop: watcher.stop,
  };
}

async function start() {
  await mkdir(join(dir, 'web/shaders'), { recursive: true });
  const files = new Set();
  for (const name of plans) {
    const plan = `${name}.gpu.json`;
    await copyFile(new URL('../' + plan, web), join(dir, plan));
    for (const entry of JSON.parse(await readFile(join(dir, plan))).sources) {
      files.add(Array.isArray(entry) ? entry[0] : entry);
    }
  }
  for (const file of files) await copyFile(new URL('../' + file, web), join(dir, file));
  for (const name of plans) watchers[name] = watch(name);
  await Promise.all(plans.map(async name => {
    await watchers[name].read();
    const packaged = await readFile(new URL(`shaders/${name}.json`, web));
    assert(packaged.equals(artifacts[name]), `Rebuild web/shaders/${name}.json with the current compiler`);
  }));
}

// A single rename makes the saved bytes visible. Timings use only Node's monotonic clock.
async function save(name, text) {
  const path = input(name);
  await writeFile(path + '.saving', text);
  const started = performance.now();
  await rename(path + '.saving', path);
  return started;
}

function check(fixture, pixels) {
  assert.equal(pixels?.length, W * H * 4, `${fixture.name} did not redraw`);
  let worst = 0;
  for (let y = 0; y < H; y++) for (let x = 0; x < W; x++) {
    const expected = reference(x, y, fixture);
    const actual = pixels.slice(4 * (y * W + x), 4 * (y * W + x) + 3);
    const delta = Math.max(...expected.map((v, c) => Math.abs(v - actual[c])));
    assert(delta <= (fixture.tolerance ?? 2), `${fixture.name} at (${x},${y}) expected ${expected}, got ${actual}`);
    worst = Math.max(worst, delta);
  }
  console.log(`${fixture.name} passed ${W * H} pixels, max channel difference ${worst}`);
}

let browser;
try {
  await start();
  browser = await launchWebGpu();
  const page = await browser.newPage();
  const errors = [];
  // The trace fires synchronously after queue.submit, before we force a canvas readback.
  // Time the callback in Node so neither browser clock skew nor a slow pixel copy is
  // attributed to shader compilation. This includes delivery of the notice to Node.
  await page.exposeFunction('markSubmitted', (edition, submission) =>
    ({ edition, submission, received: performance.now() }));
  page.on('console', m => { if (m.type() === 'error') errors.push(m.text()); });
  await page.route('**/*', async route => {
    const path = new URL(route.request().url()).pathname.slice(1);
    if (!path) return route.fulfill({ contentType: 'text/html', body: '<!doctype html>' });
    for (const name of plans) {
      if (path === `shaders/${name}.json`) {
        return route.fulfill({ contentType: 'application/json', body: artifacts[name] });
      }
    }
    if (!['presenter.js', 'renderer_webgpu.js', 'renderer_webgl2.js', 'frame_trace.js', 'post.js', 'shader.js'].includes(path)) {
      return route.abort();
    }
    return route.fulfill({ contentType: path.endsWith('.js') ? 'text/javascript' : 'text/plain',
      body: await readFile(new URL(path, web)) });
  });
  await page.goto('https://ui.test.invalid/');
  const renderer = await page.evaluateHandle(async ([width, height]) => {
    const { createWebGpuRenderer } = await import('/renderer_webgpu.js');
    const { createWebGl2Renderer } = await import('/renderer_webgl2.js');
    const { createPresenter } = await import('/presenter.js');
    const { createFrameTrace } = await import('/frame_trace.js');
    const canvas = document.createElement('canvas');
    canvas.width = width;
    canvas.height = height;
    const presenter = await createPresenter({
      canvas, size: () => [width, height],
      webGpu: () => createWebGpuRenderer(canvas, '/shaders'),
      webGl2: () => { throw Error('Expected WebGPU'); },
    });
    const fallback = await createPresenter({
      canvas: canvas.cloneNode(), size: () => [width, height], webGl2: createWebGl2Renderer,
    });
    const trace = createFrameTrace({
      onShader(mark) {
        window.timing?.notices.push(window.markSubmitted(mark.edition, mark.submission));
      },
    });
    const read = new OffscreenCanvas(width, height).getContext('2d', { willReadFrequently: true });
    window.reloadShaders = presenter.reloadShaders;
    window.capture = () => ({ ...JSON.parse(trace.capture()), shaders: trace.shaders });
    window.draw = (input, gl = false) => {
      const target = gl ? fallback : presenter;
      trace.begin(performance.now(), false);
      const frame = { rendered: !!input };
      if (input) {
        const { scale, words } = input;
        const count = words.length / 32;
        Object.assign(frame, {
          width: width / scale, height: height / scale, scale, bg_r: 0, bg_g: 0, bg_b: 0,
          instance_count: count, instance_runs_le: new Uint32Array([0, count]),
          instances_le: new Uint8Array(new Uint32Array(words).buffer), outlines_offset_words: 0,
          outlines_le: new Uint8Array(), images_runs_le: new Uint8Array(), images_le: new Uint8Array(),
        });
      }
      if (!target.present(frame, trace)) return null;
      const before = performance.now();
      read.drawImage(target.canvas, 0, 0);
      const data = read.getImageData(0, 0, width, height).data;
      if (window.timing) {
        window.timing.readPixelsMs = performance.now() - before;
        // Transport one block. Playwright otherwise serializes 12,288 channel
        // values as separate numbers, adding over a frame to this measurement.
        const bytes = new Uint8Array(data.buffer, data.byteOffset, data.byteLength);
        return bytes.toBase64 ? bytes.toBase64() : btoa(String.fromCharCode(...bytes));
      }
      return [...data];
    };
    return { canvas };
  }, [W, H]);
  console.log(browser.version(), JSON.stringify(await rendererInfo(renderer)));
  const draw = fixture => page.evaluate(input => window.draw(input), fixture && scene(fixture));
  for (const fixture of [...brushes, ...charts]) {
    const pixels = await page.evaluate(input => window.draw(input, true), scene(fixture));
    check({ ...fixture, name: 'WebGL2 ' + fixture.name }, pixels);
  }
  for (const fixture of cases) check(fixture, await draw(fixture));

  const blur = cases.at(-1);
  const clear = { name: 'live edit disabled blur', opacity: 0 };
  const original = artifacts.post;
  const post = await readFile(input('post'), 'utf8');
  const geometry = await readFile(input('geometry'), 'utf8');
  const reload = events => page.evaluate(e => window.reloadShaders(e), events);

  // The fragment still reads UV, but its producer has been removed.
  const unlinked = post.replace('gpu.uv_out(gpu.vec2(x, y))', '');
  await save('post', unlinked);
  const failed = await watchers.post.read('failed');
  assert.match(failed.payload.error, /vs_main.*fs_main/);
  assert.match(failed.payload.error, /post\.hirsel/);
  assert.deepEqual(failed.payload.inputs, [
    [source('post'), 'scene', digest(unlinked)],
    [source('geometry'), 'geometry', digest(geometry)],
  ]);
  const [diagnostic] = failed.payload.diagnostics;
  const declaration = site => {
    assert.equal(site.module, source('post'));
    return Buffer.from(unlinked).subarray(site.span.start, site.span.end).toString();
  };
  assert.equal(declaration(diagnostic.primary), 'fs_main');
  assert.deepEqual(diagnostic.secondary.map(({ site, role, label }) => [declaration(site), role, label]), [
    ['vs_main', 'declared_here', 'vertex entry vs_main declared here'],
    ['fs_main', 'declared_here', 'fragment entry fs_main declared here'],
  ]);
  check({ ...blur, name: 'link diagnostic retained the original pair' }, await draw(blur));

  await save('post', post.replace('float.gt(coverage, 0.0001f32)', 'float.gt(coverage, 2.0f32)'));
  const disabled = await watchers.post.read();
  const changed = artifacts.post;
  const prepared = (await reload({ post: disabled })).post;
  assert.deepEqual(prepared.rebuilt, ['fragment']);
  assert.deepEqual(prepared.changed, [source('post')]);
  check(clear, await draw());
  assert.equal(await draw(), null, 'edit scheduled repeated redraws');

  const invalid = JSON.parse(original);
  const fields = invalid.fragment.fields;
  [fields[2], fields[3]] = [fields[3], fields[2]];
  artifacts.post = Buffer.from(JSON.stringify(invalid));
  await assert.rejects(reload(), /interface (changed|digest mismatch)/);
  assert.equal(await draw(), null);
  check({ ...clear, name: 'stale layout refused' }, await draw(blur));
  const bad = JSON.parse(original);
  bad.fragment.source += '\ninvalid declaration';
  artifacts.post = Buffer.from(JSON.stringify(bad));
  await assert.rejects(reload(), /post .*fs_main/);
  assert.equal(await draw(), null);
  check({ ...clear, name: 'failed device pipeline refused' }, await draw(blur));

  // Corrupt only the inner rounded clip. Preserve the byte offsets, then ask
  // the browser compiler to distinguish this call from the other rounded box.
  const mapped = JSON.parse(original);
  const { fragment } = mapped;
  const wgsl = Buffer.from(fragment.source);
  const [wgslStart, wgslEnd, id] = fragment.origins.find(([a, b, i]) =>
    fragment.frames[fragment.sites[i][0]][0].endsWith('geometry.clip_coverage -> geometry.rounded_box') &&
    wgsl.subarray(a, b).includes('pow('));
  const [, file, from, to, line, column] = fragment.sites[id];
  assert.equal(mapped.inputs[file][0], source('geometry'));
  assert.match(Buffer.from(geometry).subarray(from, to).toString(), /^gpu\.pow\(/);
  wgsl.write('bad', wgslStart + wgsl.subarray(wgslStart, wgslEnd).indexOf('pow('));
  fragment.source = wgsl.toString();
  artifacts.post = Buffer.from(JSON.stringify(mapped));
  await assert.rejects(reload(), error => {
    assert(error.message.includes(`geometry.clip_coverage -> geometry.rounded_box at ${source('geometry')}:${line}:${column}`));
    assert.equal(error.message.match(/called from web\/shaders\//g)?.length, 4);
    return true;
  });
  assert.equal(await draw(), null);
  check({ ...clear, name: 'mapped device error retained the last good frame' }, await draw(blur));
  artifacts.post = changed;

  await save('post', post);
  const restored = await watchers.post.read();
  assert(artifacts.post.equals(original));
  await assert.rejects(reload({ post: disabled }), /artifact changed/);
  await reload({ post: restored });
  check({ ...blur, name: 'restored blur' }, await draw());
  const capture = await page.evaluate(() => window.capture());
  const last = capture.shaders.at(-1);
  assert.equal(last.frame, capture.frames.at(-1)[0]);
  assert.equal(last.edition, restored.payload.edition);
  assert.equal(last.submittedUs, capture.origin + capture.frames.at(-1)[10]);
  assert.equal(capture.frames.at(-1)[11], 0);
  assert.equal(last.build.artifact, digest(original));
  assert.equal(last.restored, true);
  assert.deepEqual(last.rebuilt, []);
  assert.equal(capture.shaders.at(-2).edition, disabled.payload.edition);
  console.log('First submissions', JSON.stringify(capture.shaders));

  // Every pass sees the new geometry digest, even if its emitted code did not change.
  await save('geometry', geometry.replace('0.5f32 - d * scale', '-10000.0f32 - d * scale'));
  const [panel, ink, depth] = await Promise.all(plans.map(name => watchers[name].read()));
  await assert.rejects(reload({ post: panel }), /Mixed shader sources.*geometry/);
  await assert.rejects(reload({ post: panel, scene: ink }), /Mixed shader sources.*geometry/);
  check({ ...blur, name: 'shared source refused until all passes match' }, await draw(blur));
  const shared = await reload({ post: panel, scene: ink, opaque: depth });
  for (const pass of Object.values(shared)) {
    assert.deepEqual(pass.rebuilt, pass.pass === 'opaque' ? [] : ['fragment']);
    assert.deepEqual(pass.changed, [source('geometry')]);
  }
  check({ ...clear, name: 'shared clip helper disabled blur' }, await draw());
  const firsts = (await page.evaluate(() => window.capture())).shaders.slice(-3);
  assert.deepEqual(firsts.map(s => s.pass), ['scene', 'opaque', 'post']);
  assert(firsts.every(s => s.submission === firsts[0].submission));
  assert.equal(firsts.filter(m => m.traffic).length, 1);
  assert.equal(firsts[0].traffic.postUniformBytes, 184);
  assert(firsts[0].traffic.panelCopyBytes > 0);
  assert(firsts.every(s => s.generation === firsts[0].generation));
  assert.deepEqual(firsts.map(s => s.edition), [ink.payload.edition, depth.payload.edition, panel.payload.edition]);
  console.log('Shared first submission', JSON.stringify(firsts));

  await save('geometry', geometry);
  const [postBack, sceneBack, opaqueBack] = await Promise.all(plans.map(name => watchers[name].read()));
  await reload({ scene: sceneBack, post: postBack, opaque: opaqueBack });
  check({ ...blur, name: 'restored shared helper' }, await draw());

  const layer = cases[0];
  check(layer, await draw(layer));
  const nonce = Date.now();
  const comment = `// 🌿 edit ${nonce}\n${post}`;
  await save('post', comment);
  const moved = await watchers.post.read();
  const metadata = (await reload({ post: moved })).post;
  assert.deepEqual(metadata.rebuilt, []);
  check({ ...layer, name: 'location-only edition' }, await draw());
  const trials = Number(process.env.GPU_EDIT_ROUNDS ?? 3);
  assert(Number.isSafeInteger(trials) && trials > 0 && trials <= 1000);
  const samples = [];
  for (let i = 0; i < trials; i++) {
    const factor = (0.25 + 0.5 * (i % 31) / 30).toFixed(6);
    const body = comment.replace('gpu.saturate(opacity)', `gpu.saturate(opacity * ${factor}f32)`);
    const start = await save('post', body + `\n// revision ${i}\n`);
    const event = await watchers.post.read();
    const built = performance.now();
    const result = await page.evaluate(async e => {
      await window.reloadShaders({ post: e });
      await new Promise(resolve => requestAnimationFrame(resolve));
      window.timing = { notices: [] };
      const pixels = window.draw();
      const { notices, readPixelsMs } = window.timing;
      window.timing = null;
      const last = window.capture().shaders.at(-1);
      return { pixels, last, readPixelsMs, notices: await Promise.all(notices) };
    }, event);
    const observed = performance.now();
    check({ ...layer, opacity: layer.opacity * Number(factor), name: `opacity edit ${i}` },
      Buffer.from(result.pixels, 'base64'));
    const mark = result.last;
    assert.equal(mark.edition, event.payload.edition);
    assert.deepEqual(mark.rebuilt, ['fragment']);
    assert.equal(mark.build.artifact, event.payload.sha256);
    // The edit uses the retained scene. Only the two view blocks and one
    // post block change. The final canvas copy still covers every pixel.
    assert.deepEqual(mark.traffic, {
      writes: 3, changedBytes: 0, fullBytes: 0, growthBytes: 0, sceneUniformBytes: 64,
      postUniformBytes: 92, copies: 1, panelCopyBytes: 0, canvasCopyBytes: W * H * 4,
    });
    assert.equal(result.notices.length, 1);
    const [notice] = result.notices;
    assert.equal(notice.edition, mark.edition);
    assert.equal(notice.submission, mark.submission);
    assert(notice.received >= built && notice.received <= observed);
    assert(result.readPixelsMs >= 0);
    samples.push({ saveToArtifactMs: built - start, saveToReadbackMs: observed - start,
      saveToNoticeMs: notice.received - start, readPixelsMs: result.readPixelsMs,
      compilerMs: mark.build.elapsedNs / 1e6, createMs: (mark.readyUs - mark.compilingUs) / 1000,
      reloadToSubmitMs: (mark.submittedUs - mark.requestedUs) / 1000, ...mark });
  }
  reportEdits(samples, ['compilerMs', 'saveToArtifactMs', 'createMs', 'reloadToSubmitMs',
    'saveToNoticeMs', 'readPixelsMs', 'saveToReadbackMs']);
  assert.deepEqual(errors, []);
} finally {
  await browser?.close();
  await Promise.all(Object.values(watchers).map(watcher => watcher.stop()));
  await rm(dir, { recursive: true, force: true });
}
