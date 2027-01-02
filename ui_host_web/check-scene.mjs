import assert from 'node:assert/strict';
import { readFile } from 'node:fs/promises';
import { join } from 'node:path';
import { fileURLToPath } from 'node:url';
import { launchWebGpu, rendererInfo } from './check-webgpu.mjs';
import { width, height, red, green, white, full, record, curve, cards, controls, fixtures,
  bend, edgePaint, gradient } from './scene-cases.mjs';
import { chart } from './post-cases.mjs';

// node check-scene.mjs [archived-web-directory]. SCENE_BENCH=N adds N completed
// frames per workload. The benchmark never runs on the production frame path.
// STUDIO_WEBGPU=hardware requires a physical adapter. SwiftShader is the default.
// SCENE_BENCH_SCALE sets the pixel ratio. SCENE_TIMESTAMPS=1 also times the render
// passes on the device. Query resolution and readback happen after all measured frames.
// SCENE_BENCH_ROUNDS repeats short batches, alternating the two renderers' order.
const frames = Number(process.env.SCENE_BENCH ?? 0);
const pixelRatio = Number(process.env.SCENE_BENCH_SCALE ?? 4);
const rounds = Number(process.env.SCENE_BENCH_ROUNDS ?? 1);
const timestamps = process.env.SCENE_TIMESTAMPS === '1';
if (process.env.SCENE_BENCH) {
  assert(Number.isSafeInteger(frames) && frames > 0, 'SCENE_BENCH must be a positive frame count');
  assert(Number.isSafeInteger(pixelRatio) && pixelRatio > 0, 'SCENE_BENCH_SCALE must be a positive integer');
  assert(Number.isSafeInteger(rounds) && rounds > 0, 'SCENE_BENCH_ROUNDS must be a positive integer');
}
if (timestamps) assert(frames > 0 && frames <= 2048, 'SCENE_TIMESTAMPS requires SCENE_BENCH between 1 and 2048');
const web = fileURLToPath(new URL('./web/', import.meta.url));

async function open(browser, dir) {
  const page = await browser.newPage();
  const errors = [];
  page.on('console', m => { if (m.type() === 'error') errors.push(m.text()); });
  await page.route('**/*', async route => {
    const path = new URL(route.request().url()).pathname.slice(1);
    if (!path) return route.fulfill({ contentType: 'text/html', body: '<!doctype html>' });
    if (!/^(?:[a-z_]+\.js|shaders\/[a-z_]+\.(?:json|wgsl))$/.test(path)) return route.abort();
    return route.fulfill({ body: await readFile(join(dir, path)),
      contentType: path.endsWith('.js') ? 'text/javascript' : path.endsWith('.json') ? 'application/json' : 'text/plain' });
  });
  await page.goto('https://ui.test.invalid/');
  const adapter = await page.evaluateHandle(async ([width, height, first, timestamps]) => {
    const { Scene } = await import('/presenter.js');
    const { createWebGpuRenderer } = await import('/renderer_webgpu.js');
    const canvas = new OffscreenCanvas(width, height);
    // Inspect the production render attachments before presentation converts the color space.
    const texture = GPUDevice.prototype.createTexture;
    const format = navigator.gpu.getPreferredCanvasFormat();
    let color, depth, device;
    GPUDevice.prototype.createTexture = function(desc) {
      device = this;
      if (desc.format === 'depth32float') {
        return depth = texture.call(this, { ...desc, usage: desc.usage | GPUTextureUsage.COPY_SRC });
      }
      const result = texture.call(this, desc);
      if (desc.format === format) color ??= result;
      return result;
    };
    const request = GPUAdapter.prototype.requestDevice;
    if (timestamps) {
      GPUAdapter.prototype.requestDevice = function(options = {}) {
        if (!this.features.has('timestamp-query')) throw Error('WebGPU adapter lacks timestamp-query');
        return request.call(this, { ...options, requiredFeatures: [...(options.requiredFeatures ?? []), 'timestamp-query'] });
      };
    }
    const start = performance.now();
    const renderer = await createWebGpuRenderer(canvas, '/shaders').finally(() => {
      if (timestamps) GPUAdapter.prototype.requestDevice = request;
    });
    const preparedMs = performance.now() - start;
    window.dispose = () => renderer.dispose();
    window.scene = async ({ records, scale = 1, images = [], outlines = [] }) => {
      const scene = new Scene();
      scene.view = { width: width / scale, height: height / scale, scale, bg: [0, 0, 0] };
      for (const [region, input] of [[scene.instances, records.flat()], [scene.outlines, outlines], [scene.images, images]]) {
        const backing = new Uint32Array(input.length + 16).fill(0xdeadbeef);
        region.words = backing.subarray(8, 8 + input.length);
        region.words.set(input);
        region.length = input.length;
      }
      scene.resend();
      renderer.render(scene, width, height);
      const size = width * height * 4;
      const dst = device.createBuffer({ size: 2 * size, usage: GPUBufferUsage.MAP_READ | GPUBufferUsage.COPY_DST });
      const e = device.createCommandEncoder();
      const bytesPerRow = width * 4;
      e.copyTextureToBuffer({ texture: color }, { buffer: dst, bytesPerRow }, [width, height]);
      e.copyTextureToBuffer({ texture: depth, aspect: 'depth-only' }, { buffer: dst, bytesPerRow, offset: size }, [width, height]);
      device.queue.submit([e.finish()]);
      await dst.mapAsync(GPUMapMode.READ);
      const data = dst.getMappedRange();
      const rgba = [...new Uint8Array(data, 0, size)];
      if (format === 'bgra8unorm') {
        for (let i = 0; i < rgba.length; i += 4) [rgba[i], rgba[i + 2]] = [rgba[i + 2], rgba[i]];
      }
      const z = [...new Float32Array(data, size)];
      dst.unmap();
      dst.destroy();
      return { rgba, z };
    };
    // Read one physical pixel per logical cell from the actual warmed or completed frame.
    async function samples(scale) {
      const row = canvas.width * 4, center = Math.floor(scale / 2);
      const dst = device.createBuffer({ size: row * height, usage: GPUBufferUsage.MAP_READ | GPUBufferUsage.COPY_DST });
      const e = device.createCommandEncoder();
      for (let y = 0; y < height; y++) {
        e.copyTextureToBuffer({ texture: color, origin: [0, y * scale + center] },
          { buffer: dst, offset: row * y }, [canvas.width, 1]);
      }
      device.queue.submit([e.finish()]);
      await dst.mapAsync(GPUMapMode.READ);
      const src = new Uint8Array(dst.getMappedRange()), rgba = [];
      const channels = format === 'bgra8unorm' ? [2, 1, 0, 3] : [0, 1, 2, 3];
      for (let i = 0; i < width * height; i++) {
        for (const c of channels) rgba.push(src[(i * scale + center) * 4 + c]);
      }
      dst.unmap();
      dst.destroy();
      return rgba;
    }
    window.measure = async ({ frames, scale, records, outlines = [], update, motion, verify, passes, bytesPerFrame }) => {
      const scene = new Scene();
      if (width * scale > device.limits.maxTextureDimension2D) throw Error('Benchmark exceeds adapter texture size');
      scene.view = { width, height, scale, bg: [0, 0, 0] };
      scene.instances.write(0, new Uint8Array(new Uint32Array(records.flat()).buffer));
      scene.outlines.write(0, new Uint8Array(new Uint32Array(outlines).buffer));
      if (canvas.width !== width * scale) color = null;
      canvas.width = width * scale;
      canvas.height = height * scale;
      const render = () => renderer.render(scene, canvas.width, canvas.height);
      // Exclude resize, buffer growth and the first driver draws.
      for (let i = 0; i < 4; i++) render();
      await device.queue.onSubmittedWorkDone();
      const initial = verify && await samples(scale);
      const counts = { uploaded: 0, submissions: 0, modules: 0, pipelines: 0, buffers: 0 };
      const undo = [];
      function count(proto, key, counter, size = () => 1) {
        const method = proto[key];
        proto[key] = function(...args) {
          counts[counter] += size(...args);
          return method.apply(this, args);
        };
        undo.push(() => { proto[key] = method; });
      }
      const timesMs = [];
      // A set per pass keeps 2048 frames within WebGPU's 4096 queries per set.
      const queries = timestamps && passes.map(() => device.createQuerySet({ type: 'timestamp', count: 2 * frames }));
      let slot = 0;
      try {
        const begin = GPUCommandEncoder.prototype.beginRenderPass;
        GPUCommandEncoder.prototype.beginRenderPass = function(desc) {
          const kind = desc.depthStencilAttachment ? 'scene' : 'post';
          if (desc.timestampWrites || passes[slot] !== kind) throw Error(`Unexpected ${kind} pass at ${slot}`);
          const index = slot++;
          if (!queries) return begin.call(this, desc);
          const at = 2 * timesMs.length;
          return begin.call(this, { ...desc, timestampWrites: {
            querySet: queries[index], beginningOfPassWriteIndex: at, endOfPassWriteIndex: at + 1,
          } });
        };
        undo.push(() => { GPUCommandEncoder.prototype.beginRenderPass = begin; });
        count(GPUDevice.prototype, 'createShaderModule', 'modules');
        count(GPUDevice.prototype, 'createRenderPipeline', 'pipelines');
        count(GPUDevice.prototype, 'createRenderPipelineAsync', 'pipelines');
        count(GPUDevice.prototype, 'createBuffer', 'buffers');
        count(GPUQueue.prototype, 'submit', 'submissions');
        count(GPUQueue.prototype, 'writeBuffer', 'uploaded', (buffer, dst, src, first = 0, length) => {
          const unit = src.BYTES_PER_ELEMENT ?? 1;
          return length == null ? src.byteLength - first * unit : length * unit;
        });
        const changed = new Float32Array(motion ? 4 : 1);
        const bytes = new Uint8Array(changed.buffer);
        for (let i = 0; i < frames; i++) {
          if (update !== undefined) {
            if (motion) changed.set(motion[i % motion.length]);
            else changed[0] = (i % 16) / 16;
            scene.instances.write(update, bytes);
          }
          slot = 0;
          const before = performance.now();
          render();
          await device.queue.onSubmittedWorkDone();
          timesMs.push(performance.now() - before);
          if (counts.uploaded !== (i + 1) * bytesPerFrame) throw Error(`Unexpected upload at frame ${i}`);
          if (slot !== passes.length) throw Error(`Frame ${i} drew ${slot} of ${passes.length} passes`);
        }
      } finally {
        for (const restore of undo) restore();
      }
      const result = { physical: [canvas.width, canvas.height], timesMs, ...counts };
      if (verify) result.samples = [initial, await samples(scale)];
      if (queries) {
        const stride = Math.ceil(16 * frames / 256) * 256;
        const size = stride * queries.length;
        const resolution = device.createBuffer({ size, usage: GPUBufferUsage.QUERY_RESOLVE | GPUBufferUsage.COPY_SRC });
        const read = device.createBuffer({ size, usage: GPUBufferUsage.MAP_READ | GPUBufferUsage.COPY_DST });
        const copy = device.createCommandEncoder();
        queries.forEach((q, i) => copy.resolveQuerySet(q, 0, 2 * frames, resolution, i * stride));
        copy.copyBufferToBuffer(resolution, 0, read, 0, size);
        device.queue.submit([copy.finish()]);
        await read.mapAsync(GPUMapMode.READ);
        const ns = new BigUint64Array(read.getMappedRange());
        const perPass = passes.map((kind, j) => ({ kind, timesMs: Array.from({ length: frames }, (_, i) => {
          const at = j * stride / 8 + 2 * i;
          if (!ns[at] || ns[at + 1] < ns[at]) throw Error(`Invalid ${kind} timestamp at frame ${i}`);
          return Number(ns[at + 1] - ns[at]) / 1e6;
        }) }));
        result.passMs = timesMs.map((_, i) => perPass.reduce((sum, p) => sum + p.timesMs[i], 0));
        if (passes.length > 1) result.perPass = perPass;
        read.unmap();
        read.destroy();
        resolution.destroy();
        queries.forEach(q => q.destroy());
      }
      return result;
    };
    // Include lazy pipeline work in the first completed draw, regardless of
    // whether the renderer creates its pipelines synchronously or asynchronously.
    const sample = await window.scene({ records: [first] });
    const firstReadbackMs = performance.now() - start;
    if (sample.rgba[0] !== 255 || sample.z[0] === 1) throw Error('First draw did not write color and depth');
    return { canvas, format, preparedMs, firstReadbackMs };
  }, [width, height, record(0, full, red, { aux: [0, 0, 1] }), timestamps]);
  const { preparedMs, firstReadbackMs, ...device } = await rendererInfo(adapter);
  console.log(dir, browser.version(), { ...device, preparedMs, firstReadbackMs });
  return {
    device,
    async measure({ expected, final, tolerance, passes = ['scene'], ...workload }, round) {
      const changed = workload.motion ? 16 : workload.update === undefined ? 0 : 4;
      const bytesPerFrame = 64 + changed + 92 * passes.filter(kind => kind === 'post').length;
      const { samples, ...result } = await page.evaluate(input => window.measure(input),
        { ...workload, passes, bytesPerFrame, verify: !!expected, frames, scale: pixelRatio });
      assert.deepEqual(errors, []);
      assert.equal(result.modules + result.pipelines + result.buffers, 0);
      assert.equal(result.submissions, frames);
      assert.equal(result.uploaded, bytesPerFrame * frames);
      if (expected) {
        const center = Math.floor(pixelRatio / 2);
        for (const [step, oracle] of [expected, final ?? expected].entries()) {
          const rgba = samples[step];
          assert.equal(rgba.length, width * height * 4);
          for (let i = 0; i < width * height; i++) {
            const x = (i % width) * pixelRatio + center, y = Math.floor(i / width) * pixelRatio + center;
            const target = oracle(x, y).slice(0, 4), actual = rgba.slice(4 * i, 4 * i + 4);
            assert(target.every((v, k) => Math.abs(v - actual[k]) <= tolerance),
              `${workload.name} ${step ? 'final' : 'initial'} (${x},${y}) expected ${target}, got ${actual}`);
          }
        }
        result.checkedPixels = samples.length * width * height;
        if (final) {
          result.changedChannels = samples[1].filter((v, i) => Math.abs(v - samples[0][i]) > 2 * tolerance).length;
          assert(result.changedChannels > 0, `Stale frame in ${workload.name}`);
        }
      }
      function summary(values) {
        assert.equal(values.length, frames);
        assert(values.every(t => Number.isFinite(t) && t >= 0) && values.some(t => t > 0), 'Invalid frame timings');
        const sorted = [...values].sort((a, b) => a - b);
        const p = q => sorted[Math.ceil(frames * q) - 1];
        return { p50Ms: p(0.5), p95Ms: p(0.95), over16ms: sorted.filter(t => t > 1000 / 60).length };
      }
      console.log(JSON.stringify({ dir, workload: workload.name, round, frames, passes, bytesPerFrame,
        ...result, ...summary(result.timesMs),
        pass: timestamps ? summary(result.passMs) : undefined }));
    },
    async draw({ expected, ...fixture }) {
      const pixels = await page.evaluate(input => window.scene(input), fixture);
      assert.deepEqual(errors, []);
      return pixels;
    },
    async close() {
      await page.evaluate(() => window.dispose());
      await page.close();
    },
  };
}

function check(fixture, actual, reference, rebased) {
  const { expected, name, tolerance = 0 } = fixture;
  assert.equal(actual.z.length, width * height);
  assert.equal(actual.rgba.length, width * height * 4);
  assert(expected || reference || rebased, `Missing oracle for ${name}`);
  const worst = {};
  for (let i = 0; i < width * height; i++) {
    const x = i % width, y = Math.floor(i / width);
    const pixel = [...actual.rgba.slice(4 * i, 4 * i + 4), actual.z[i]];
    function compare(label, target) {
      const delta = Math.max(...target.slice(0, 4).map((v, k) => Math.abs(v - pixel[k])));
      const depth = Array.isArray(target[4]) ? target[4].includes(pixel[4]) : target[4] === pixel[4];
      assert(delta <= tolerance && depth,
        `${name} at (${x},${y}) ${label} expected ${target}, got ${pixel}`);
      worst[label] = Math.max(worst[label] ?? 0, delta);
    }
    if (expected) compare('cpu', expected(x, y));
    if (reference) compare('reference', [...reference.rgba.slice(4 * i, 4 * i + 4), reference.z[i]]);
    if (rebased) compare('rebased', [...rebased.rgba.slice(4 * i, 4 * i + 4), rebased.z[i]]);
  }
  console.log(`${name}: ${width * height} colors and depths, maximum channel error`, worst);
}

function brushWorkloads(scale) {
  function moving(kind, make) {
    // Translating all four heights leaves the chord bound unchanged.
    const motion = Array.from({ length: 16 }, (_, i) => bend.slice(2).map(y => y + (i + 1) / 64));
    const first = make(bend);
    const last = make([...bend.slice(0, 2), ...motion[(frames - 1) % motion.length]]);
    const index = first.records.findIndex(row => row[17] === kind);
    assert(index >= 0);
    assert.equal(first.records[index][29], last.records[index][29]);
    return { ...first, final: last.expected, update: index * 32 + 20, motion };
  }
  return [
    gradient('full-size gradient', scale, [1, 0.5], [[0, red], [0.25, white], [0.625, green], [1, [0, 0, 0.5, 0.5]]],
      full.map(v => v * scale)),
    moving(16, path => edgePaint('moving stroke and glow', scale, 4, [0, 0, 0, 0], 2.75, 6, { path, zoom: scale })),
    { ...moving(9, path => chart('moving ClipCurve group', scale, 4, path, false, scale)),
      passes: ['scene', 'scene', 'post', 'scene'] },
  ];
}

const browser = await launchWebGpu();
try {
  const previous = process.argv[2];
  const earlier = process.env.SCENE_REFERENCE_FIRST && previous ? await open(browser, previous) : null;
  const candidate = await open(browser, web);
  const reference = earlier ?? (previous ? await open(browser, previous) : null);
  if (reference) assert.deepEqual(candidate.device, reference.device, 'Candidate and reference adapters must match');
  for (const fixture of fixtures) {
    check(fixture, await candidate.draw(fixture), await reference?.draw(fixture));
  }
  for (const args of controls) {
    const fixture = cards(...args);
    const output = await candidate.draw(fixture);
    assert(output.rgba.some((v, i) => i % 4 !== 3 && v > 0), `Empty ${fixture.name}`);
    // Transfer whole cells from the camera offset to the wrapped 32-bit origin.
    check(fixture, output, await reference?.draw(fixture), await candidate.draw(cards(...args, -17)));
  }
  const field = (ticks, waves, digits) => candidate.draw(cards(56, ticks, 0, 0, waves, digits));
  const base = (await field(7, false, false)).rgba;
  for (const variant of [await field(0x80000007, false, false), await field(7, true, false), await field(7, false, true)]) {
    const changed = variant.rgba.filter((v, i) => Math.abs(v - base[i]) > 2).length;
    assert(changed > 24, `Expected clock, pulse and glyph changes to be visible, saw ${changed} changed channels`);
  }
  if (frames) {
    const boxes = Array.from({ length: 48 }, (_, i) =>
      record(0, [8 * (i % 8), 8 * Math.floor(i / 8), 8, 8], i % 2 ? green : red, { aux: [0, 0, 1] }));
    const glyphs = Array.from({ length: 48 }, (_, i) =>
      record(2, [8 * (i % 8), 8 * Math.floor(i / 8), 8, 8], white,
        { space: 1, uv: [0, 0, 1, 1], border: [0, 1], sigma: 1 / 8, aux: [1, 1] }));
    const workloads = [
      { name: 'static opaque grid', records: boxes },
      { name: 'scroll quadratic text', records: [record(15, [0, 0, 0, 0]), ...glyphs], outlines: curve, update: 0 },
      { ...cards(42, 0xfffffff1, -0.42, 0.2, true, true), name: 'animate card field', update: 22 },
      ...brushWorkloads(pixelRatio),
    ];
    const targets = earlier ? [reference, candidate] : reference ? [candidate, reference] : [candidate];
    for (const workload of workloads) for (let round = 1; round <= rounds; round++) {
      for (const target of targets) await target.measure(workload, round);
      targets.reverse();
    }
  }
  await candidate.close();
  await reference?.close();
} finally {
  await browser.close();
}
