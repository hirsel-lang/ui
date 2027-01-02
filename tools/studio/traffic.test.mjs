import test from 'node:test';
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { createFrameTrace } from '../../ui_host_web/web/frame_trace.js';
import { Scene } from '../../ui_host_web/web/presenter.js';
import { createWebGpuRenderer } from '../../ui_host_web/web/renderer_webgpu.js';
import { perfetto, readTrace } from './timing.mjs';

async function renderer(t) {
  const pair = name => JSON.parse(readFileSync(new URL('../../ui_host_web/web/shaders/' + name + '.json', import.meta.url)));
  const files = { scene: pair('scene'), opaque: pair('opaque'), post: pair('post') };
  t.mock.method(globalThis, 'fetch', async url => ({ ok: true, json: () => structuredClone(files[url.slice(1, -5)]) }));
  const writes = [], copies = [], submits = [], built = [], draws = [];
  const noop = () => {};
  const resource = spec => ({ ...spec, destroy: noop, createView: noop });
  const gpu = {
    lost: new Promise(() => {}), destroy: noop, limits: { minStorageBufferOffsetAlignment: 256 },
    pushErrorScope: noop, popErrorScope: noop,
    createRenderPipelineAsync(spec) {
      const pipeline = resource(spec);
      built.push(pipeline);
      return pipeline;
    },
    createShaderModule: spec => ({ ...spec, getCompilationInfo: async () => ({ messages: [] }) }),
    createBuffer: resource, createBindGroupLayout: resource, createPipelineLayout: resource, createSampler: resource,
    createBindGroup: resource, createTexture: resource,
    createCommandEncoder: () => ({
      beginRenderPass() {
        let pipeline;
        const groups = [];
        return {
          setScissorRect: noop, end: noop,
          setPipeline(next) { pipeline = next; },
          setBindGroup(i, group) { groups[i] = group; },
          draw() {
            for (const [i, layout] of pipeline.layout.bindGroupLayouts.entries()) assert.equal(groups[i].layout, layout);
            draws.push({ pipeline, buffers: groups[0] });
          },
        };
      },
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
  return { host, ...files, submits, built, draws, gpu };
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

  const first = draw();
  assert.deepEqual(first.map(m => m.pass), ['scene', 'opaque', 'post']);
  assert.deepEqual(first[0].traffic, {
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

test('independent draws keep the other pipeline on edit, failure and undo', async t => {
  const { host, scene, opaque, built, draws, gpu } = await renderer(t);
  assert.equal(opaque.vertex.source, scene.vertex.source);
  assert(!opaque.inputs.some(([path]) => /\/(scene|paint|glyph|card)\.hirsel$/.test(path)));
  const model = new Scene();
  model.view = { width: 16, height: 12, scale: 1, bg: [0, 0, 0] };
  const submit = () => host.render(model, 16, 12);
  const labels = () => built.splice(0).map(p => p.label).sort();
  assert.deepEqual(labels(), ['post-blend', 'post-replace', 'scene-blend', 'scene-opaque']);
  assert.equal(submit(), undefined);
  model.instances.write(0, new Uint8Array(32 * 4));
  assert.deepEqual(submit().map(m => m.pass), ['scene', 'opaque']);
  const [depth, blend] = draws;
  assert.equal(depth.pipeline.depthStencil.depthWriteEnabled, true);
  assert.equal(blend.pipeline.depthStencil.depthWriteEnabled, false);
  assert.equal(depth.buffers.entries.length, 1);
  assert.equal(blend.buffers.entries.length, 3);
  assert.equal(depth.buffers.entries[0].resource.buffer, blend.buffers.entries[0].resource.buffer);

  const source = scene.fragment.source;
  scene.fragment.source += '\n';
  await host.reloadShaders();
  assert.deepEqual(labels(), ['scene-blend']);
  model.instances.write(0, new Uint8Array(3 * 32 * 4));
  const [edit] = submit();
  assert.equal(edit.pass, 'scene');
  assert.deepEqual(edit.rebuilt, ['fragment']);
  assert.equal(draws.at(-2).pipeline, depth.pipeline);
  assert.notEqual(draws.at(-1).pipeline, blend.pipeline);
  assert.notEqual(draws.at(-2).buffers, depth.buffers);
  assert.equal(draws.at(-2).buffers.entries[0].resource.buffer, draws.at(-1).buffers.entries[0].resource.buffer);
  const selected = draws.at(-1).pipeline;

  const quad = scene.inputs.find(([path]) => path.endsWith('quad.hirsel'));
  const hash = quad[2];
  quad[2] = 'f'.repeat(64);
  await assert.rejects(host.reloadShaders(), /Mixed shader sources.*quad/);
  quad[2] = hash;
  const create = gpu.createRenderPipelineAsync;
  gpu.createRenderPipelineAsync = async () => { throw Error('rejected pipeline'); };
  opaque.fragment.source += '\n';
  await assert.rejects(host.reloadShaders(), /opaque .*rejected pipeline/);
  gpu.createRenderPipelineAsync = create;
  assert.equal(submit(), undefined);
  assert.equal(draws.at(-2).pipeline, depth.pipeline);
  assert.equal(draws.at(-1).pipeline, selected);

  await host.reloadShaders();
  assert.deepEqual(labels(), ['scene-opaque']);
  const notices = submit();
  assert.deepEqual(notices.map(m => m.pass), ['opaque']);
  assert.equal(notices[0].traffic.sceneUniformBytes, 64);
  assert.equal(draws.at(-1).pipeline, selected);
  const nextDepth = draws.at(-2).pipeline;
  assert.notEqual(nextDepth, depth.pipeline);
  scene.fragment.source = source;
  await host.reloadShaders();
  assert.deepEqual(labels(), []);
  const [undo] = submit();
  assert.equal(undo.restored, true);
  assert.equal(undo.pass, 'scene');
  assert.equal(draws.at(-2).pipeline, nextDepth);
  assert.equal(draws.at(-1).pipeline, blend.pipeline);
});
