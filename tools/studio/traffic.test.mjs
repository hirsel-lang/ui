import test from 'node:test';
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { createFrameTrace } from '../../ui_host_web/web/frame_trace.js';
import { Scene } from '../../ui_host_web/web/presenter.js';
import { createWebGpuRenderer } from '../../ui_host_web/web/renderer_webgpu.js';
import { perfetto, readTrace } from './timing.mjs';

async function renderer(t) {
  const pair = name => JSON.parse(readFileSync(new URL('../../ui_host_web/web/shaders/' + name + '.json', import.meta.url)));
  const scene = pair('scene'), post = pair('post');
  t.mock.method(globalThis, 'fetch', async url => ({ ok: true, json: () => structuredClone(url.endsWith('/scene.json') ? scene : post) }));
  const writes = [], copies = [], submits = [];
  const noop = () => {};
  const resource = spec => ({ ...spec, destroy: noop, createView: noop });
  const gpu = {
    lost: new Promise(() => {}), destroy: noop, limits: { minStorageBufferOffsetAlignment: 256 },
    pushErrorScope: noop, popErrorScope: noop, createRenderPipelineAsync: resource, createShaderModule: resource,
    createBuffer: resource, createBindGroupLayout: resource, createPipelineLayout: resource, createSampler: resource,
    createBindGroup: resource, createTexture: resource,
    createCommandEncoder: () => ({
      beginRenderPass: () => ({ setScissorRect: noop, setPipeline: noop, setBindGroup: noop, draw: noop, end: noop }),
      copyTextureToTexture(src, dst, [w, h, depth]) { copies.push(w * h * depth * 4); },
      finish: noop,
    }),
    queue: {
      writeBuffer(buffer, offset, data, first = 0, count) {
        const unit = data.BYTES_PER_ELEMENT ?? 1;
        writes.push(count === undefined ? data.byteLength - first * unit : count * unit);
      },
      submit() { submits.push({ writes: writes.splice(0), copies: copies.splice(0) }); },
      onSubmittedWorkDone: async () => {},
    },
  };
  globalThis.GPUShaderStage = { VERTEX: 1, FRAGMENT: 2 };
  globalThis.GPUTextureUsage = { RENDER_ATTACHMENT: 1, COPY_SRC: 2, COPY_DST: 4, TEXTURE_BINDING: 8 };
  globalThis.GPUBufferUsage = { STORAGE: 1, COPY_DST: 2 };
  navigator.gpu = { getPreferredCanvasFormat: () => 'bgra8unorm', requestAdapter: () => ({ requestDevice: () => gpu }) };
  const canvas = { getContext: () => ({ configure: noop, unconfigure: noop, getCurrentTexture: () => ({ width: 10, height: 7 }) }) };
  const host = await createWebGpuRenderer(canvas, '');
  t.after(() => host.dispose());
  return { host, scene, post, submits };
}

test('first-use traffic matches submitted writes and clipped texture copies once per frame', async t => {
  const { host, scene, post, submits } = await renderer(t);
  const trace = createFrameTrace();
  const model = new Scene();
  model.view = { width: 16, height: 12, scale: 1, bg: [0, 0, 0] };
  const words = new Uint32Array(3 * 32);
  const floats = new Float32Array(words.buffer);
  floats.set([1, 2, 8, 6], 64);
  words[64 + 17] = 11;
  floats[64 + 18] = 1;
  floats.set([1, 2, 9, 8], 64 + 24);
  model.instances.write(0, new Uint8Array(words.buffer));
  model.outlines.write(0, new Uint8Array(16));
  model.images.resize(8);
  model.images.write(2, new Uint8Array(8));
  model.images.write(3, new Uint8Array(4));

  function draw() {
    trace.begin(performance.now(), false);
    const marks = host.render(model, 16, 12);
    trace.submitted(true, marks);
    if (!marks) return;
    assert.equal(marks.filter(m => m.traffic).length, 1);
    const { traffic: a, submission } = marks[0];
    const { writes, copies } = submits.at(-1);
    const sum = values => values.reduce((x, y) => x + y, 0);
    assert.equal(submission, submits.length);
    assert.equal(a.writes, writes.length);
    assert.equal(a.copies, copies.length);
    assert.equal(a.changedBytes + a.fullBytes + a.growthBytes + a.sceneUniformBytes + a.postUniformBytes, sum(writes));
    assert.equal(a.panelCopyBytes + a.canvasCopyBytes, sum(copies));
    return marks;
  }

  const both = draw();
  assert.deepEqual(both.map(m => m.pass), ['scene', 'post']);
  assert.deepEqual(both[0].traffic, {
    writes: 8, changedBytes: 12, fullBytes: 16, growthBytes: 384, sceneUniformBytes: 64,
    postUniformBytes: 184, copies: 2, panelCopyBytes: 192, canvasCopyBytes: 280,
  });
  assert.equal(draw(), undefined);
  scene.edition = 'a'.repeat(64);
  await host.reloadShaders();
  model.resend();
  const [hit] = draw();
  assert.equal(hit.traffic.fullBytes, 432);
  assert.equal(hit.traffic.growthBytes, 0);
  assert.equal(hit.traffic.postUniformBytes, 0);
  assert.equal(hit.traffic.panelCopyBytes, 192);
  post.edition = 'b'.repeat(64);
  await host.reloadShaders();
  model.resend();
  assert.equal(draw(), undefined);
  model.instances.write(64 + 18, new Uint8Array(new Float32Array([2]).buffer));
  const [miss] = draw();
  assert.equal(miss.pass, 'post');
  assert.equal(miss.traffic.changedBytes, 4);
  assert.equal(miss.traffic.fullBytes, 0);
  assert.equal(miss.traffic.postUniformBytes, 184);

  post.edition = 'c'.repeat(64);
  post.fragment.source += '\n';
  await host.reloadShaders();
  model.images.write(19, new Uint8Array(4));
  const [rebuilt] = draw();
  assert.deepEqual(rebuilt.rebuilt, ['fragment']);
  assert.equal(rebuilt.traffic.changedBytes, 0);
  assert.equal(rebuilt.traffic.growthBytes, 80);
  assert.equal(rebuilt.traffic.postUniformBytes, 184);

  const frames = readTrace(JSON.parse(trace.capture()));
  const marks = trace.shaders;
  const events = perfetto(frames, marks).traceEvents.filter(e => e.args.gpu_buffer_writes !== undefined);
  assert.deepEqual(events.map(e => [e.name, e.args.submission, e.args.gpu_scene_full_bytes]),
    [['First use', 1, 16], ['First use', 3, 432], ['First use', 5, 0], ['First use', 6, 0]]);
  assert.equal(events[0].args.uploaded_bytes, 0);
  assert.equal(events[0].args.gpu_canvas_copy_bytes, 280);
  assert.equal(events[0].args.gpu_scene_growth_bytes, 384);
  assert.equal(events[1].args.gpu_post_uniform_bytes, 0);
  assert.equal(events[2].args.gpu_scene_changed_bytes, 4);
  assert.throws(() => perfetto(frames, [marks[0], { ...marks[1], traffic: marks[0].traffic }]), /duplicate/);
  assert.throws(() => perfetto(frames, [{ ...marks[0], traffic: { ...marks[0].traffic, writes: -1 } }]), /Invalid/);
});
