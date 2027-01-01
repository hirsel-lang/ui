// WebGPU renderer for Hirsel UI (uber.wgsl + post.wgsl).
// Implements early-Z opaque pre-pass, translucent painter's pass, Windfoil GPU glyph curves,
// bilinear images, multi-pass BackdropBlur frosted glass, and offscreen KIND_LAYER group opacity.

import { Backdrops } from './presenter.js';

const KIND_LAYER = 8;
const KIND_LAYER_END = 9;
const KIND_BACKDROP_BLUR = 11;
const INSTANCE_WORDS = 32;
export const POST_FIELDS = Object.freeze([
  'src', 'taps', 'src_w', 'src_h',
  'x', 'y', 'width', 'height', 'tl', 'tr', 'br', 'bl',
  'clip_l', 'clip_t', 'clip_r', 'clip_b',
  'origin_x', 'origin_y', 'scale', 'opacity', 'mode', 'radius', 'clip_flags',
]);
const POST = Object.fromEntries(POST_FIELDS.map((name, word) => [name, word]));
const POST_BYTES = POST_FIELDS.length * 4;

function align16(n) {
  return Math.max(16, (n + 15) & ~15);
}

export async function createWebGpuRenderer(canvas, shaderBaseUrl, signal) {
  if (!navigator.gpu) {
    throw new Error('navigator.gpu is not available');
  }
  const adapter = await navigator.gpu.requestAdapter();
  signal?.throwIfAborted();
  if (!adapter) {
    throw new Error('No WebGPU adapter found');
  }
  const device = await adapter.requestDevice();
  try {
    return await configure(canvas, shaderBaseUrl, device, signal);
  } catch (error) {
    device.destroy();
    throw error;
  }
}

async function configure(canvas, shaderBaseUrl, device, signal) {
  signal?.throwIfAborted();
  const format = navigator.gpu.getPreferredCanvasFormat();

  const [uberCode, postCode] = await Promise.all([
    fetch(`${shaderBaseUrl}/uber.wgsl`, { signal }).then((r) => {
      if (!r.ok) throw new Error(`Failed to fetch uber.wgsl: ${r.status}`);
      return r.text();
    }),
    fetch(`${shaderBaseUrl}/post.wgsl`, { signal }).then((r) => {
      if (!r.ok) throw new Error(`Failed to fetch post.wgsl: ${r.status}`);
      return r.text();
    }),
  ]);

  signal?.throwIfAborted();
  const uberMod = device.createShaderModule({ label: 'hirsel-uber', code: uberCode });
  const postMod = device.createShaderModule({ label: 'hirsel-post', code: postCode });

  const uberBgl = device.createBindGroupLayout({
    entries: [
      { binding: 0, visibility: GPUShaderStage.VERTEX | GPUShaderStage.FRAGMENT, buffer: { type: 'uniform' } },
      { binding: 1, visibility: GPUShaderStage.VERTEX | GPUShaderStage.FRAGMENT, buffer: { type: 'read-only-storage' } },
      { binding: 2, visibility: GPUShaderStage.FRAGMENT, buffer: { type: 'read-only-storage' } },
      { binding: 3, visibility: GPUShaderStage.FRAGMENT, buffer: { type: 'read-only-storage' } },
    ],
  });
  const uberLayout = device.createPipelineLayout({ bindGroupLayouts: [uberBgl] });

  const premulBlend = {
    color: { srcFactor: 'one', dstFactor: 'one-minus-src-alpha', operation: 'add' },
    alpha: { srcFactor: 'one', dstFactor: 'one-minus-src-alpha', operation: 'add' },
  };

  const pipeOpaque = device.createRenderPipeline({
    label: 'uber-opaque',
    layout: uberLayout,
    vertex: { module: uberMod, entryPoint: 'vs_main' },
    fragment: { module: uberMod, entryPoint: 'fs_main', targets: [{ format }] },
    primitive: { topology: 'triangle-strip', stripIndexFormat: undefined },
    depthStencil: { format: 'depth32float', depthWriteEnabled: true, depthCompare: 'less-equal' },
  });

  const pipeBlend = device.createRenderPipeline({
    label: 'uber-blend',
    layout: uberLayout,
    vertex: { module: uberMod, entryPoint: 'vs_main' },
    fragment: { module: uberMod, entryPoint: 'fs_main', targets: [{ format, blend: premulBlend }] },
    primitive: { topology: 'triangle-strip', stripIndexFormat: undefined },
    depthStencil: { format: 'depth32float', depthWriteEnabled: false, depthCompare: 'less-equal' },
  });

  const postBgl = device.createBindGroupLayout({
    entries: [
      { binding: POST.src, visibility: GPUShaderStage.FRAGMENT, texture: { sampleType: 'float' } },
      { binding: POST.taps, visibility: GPUShaderStage.FRAGMENT, sampler: { type: 'filtering' } },
    ],
  });
  const postParamsBgl = device.createBindGroupLayout({
    entries: [{
      binding: 0, visibility: GPUShaderStage.FRAGMENT,
      buffer: { type: 'read-only-storage', hasDynamicOffset: true, minBindingSize: POST_BYTES },
    }],
  });
  const postLayout = device.createPipelineLayout({ bindGroupLayouts: [postBgl, postParamsBgl] });

  const postPipeline = (label, blend) => device.createRenderPipelineAsync({
    label,
    layout: postLayout,
    vertex: { module: postMod, entryPoint: 'vs_main' },
    fragment: { module: postMod, entryPoint: 'fs_main', targets: [{ format, blend }] },
    primitive: { topology: 'triangle-list' },
  });
  const [pipePostReplace, pipePostBlend] = await Promise.all([
    postPipeline('post-replace'), postPipeline('post-blend', premulBlend),
  ]);

  // A canvas that has given out a WebGPU context gives out no WebGL2 one.
  signal?.throwIfAborted();
  const context = canvas.getContext('webgpu');
  if (!context) {
    throw new Error('Failed to create webgpu canvas context');
  }
  context.configure({
    device,
    format,
    alphaMode: 'opaque',
    usage: GPUTextureUsage.RENDER_ATTACHMENT | GPUTextureUsage.COPY_DST,
  });

  const layerSampler = device.createSampler({ magFilter: 'linear', minFilter: 'linear' });
  const blurSampler = device.createSampler({
    magFilter: 'nearest', minFilter: 'nearest', addressModeU: 'clamp-to-edge', addressModeV: 'clamp-to-edge',
  });

  const globalsOpaqueBuf = device.createBuffer({
    size: 32,
    usage: GPUBufferUsage.UNIFORM | GPUBufferUsage.COPY_DST,
  });
  const globalsBlendBuf = device.createBuffer({
    size: 32,
    usage: GPUBufferUsage.UNIFORM | GPUBufferUsage.COPY_DST,
  });
  let postParamsBuf;
  let postParamsGroup;
  const alignment = device.limits.minStorageBufferOffsetAlignment;
  const postStride = Math.ceil(POST_BYTES / alignment) * alignment;
  const colorUsage = GPUTextureUsage.RENDER_ATTACHMENT | GPUTextureUsage.TEXTURE_BINDING |
    GPUTextureUsage.COPY_SRC | GPUTextureUsage.COPY_DST;
  const colorTexture = (w, h) => device.createTexture({ size: [w, h], format, usage: colorUsage });
  const panels = new Backdrops(colorTexture, texture => texture.destroy());

  const createStorage = (size) =>
    device.createBuffer({ size, usage: GPUBufferUsage.STORAGE | GPUBufferUsage.COPY_DST });
  let instBuf = createStorage(256);
  let outlineBuf = createStorage(64);
  let imageBuf = createStorage(64);
  let bgOpaque = null;
  let bgBlend = null;

  function rebuildUberBindGroups() {
    bgOpaque = device.createBindGroup({
      layout: uberBgl,
      entries: [
        { binding: 0, resource: { buffer: globalsOpaqueBuf } },
        { binding: 1, resource: { buffer: instBuf } },
        { binding: 2, resource: { buffer: outlineBuf } },
        { binding: 3, resource: { buffer: imageBuf } },
      ],
    });
    bgBlend = device.createBindGroup({
      layout: uberBgl,
      entries: [
        { binding: 0, resource: { buffer: globalsBlendBuf } },
        { binding: 1, resource: { buffer: instBuf } },
        { binding: 2, resource: { buffer: outlineBuf } },
        { binding: 3, resource: { buffer: imageBuf } },
      ],
    });
  }
  rebuildUberBindGroups();

  let texW = 0;
  let texH = 0;
  let mainTex = null;
  let depthTex = null;
  let layerTexs = [];

  function ensureTargets(pw, ph) {
    if (pw === texW && ph === texH && mainTex) return;
    if (mainTex) mainTex.destroy();
    panels.trim();
    if (depthTex) depthTex.destroy();
    for (const lt of layerTexs) lt.destroy();
    layerTexs = [];

    texW = Math.max(1, pw | 0);
    texH = Math.max(1, ph | 0);
    mainTex = colorTexture(texW, texH);
    depthTex = device.createTexture({
      size: [texW, texH],
      format: 'depth32float',
      usage: GPUTextureUsage.RENDER_ATTACHMENT,
    });

  }

  // Writes what changed in a region of the scene, or all of it into a larger buffer.
  function sync(cur, region) {
    const changes = region.take();
    const need = align16(region.length * 4);
    if (cur.size >= need) {
      for (const [start, end] of changes) {
        device.queue.writeBuffer(cur, start * 4, region.words, start, end - start);
      }
      return cur;
    }
    cur.destroy();
    const grown = createStorage(align16(Math.max(need, cur.size * 2)));
    device.queue.writeBuffer(grown, 0, region.words, 0, region.length);
    return grown;
  }

  function syncScene(scene) {
    const next = [sync(instBuf, scene.instances), sync(outlineBuf, scene.outlines), sync(imageBuf, scene.images)];
    if (next[0] === instBuf && next[1] === outlineBuf && next[2] === imageBuf) return;
    [instBuf, outlineBuf, imageBuf] = next;
    rebuildUberBindGroups();
  }

  const globalsScratch = new ArrayBuffer(32);
  const globalsF32 = new Float32Array(globalsScratch);
  const globalsU32 = new Uint32Array(globalsScratch);
  const postScratch = new ArrayBuffer(POST_BYTES);
  const postF32 = new Float32Array(postScratch);
  const postU32 = new Uint32Array(postScratch);

  return {
    backend: 'WebGPU',
    lost: device.lost,
    dispose() {
      panels.trim();
      context.unconfigure();
      device.destroy();
    },

    render(scene, physW, physH) {
      ensureTargets(physW, physH);
      syncScene(scene);
      const frame = scene.view;
      const count = scene.count;

      const depthScale = 0.9 / Math.max(count + 2, 16);
      globalsF32[0] = frame.width;
      globalsF32[1] = frame.height;
      globalsF32[2] = frame.scale;
      globalsF32[3] = depthScale;
      globalsU32[4] = 1;
      device.queue.writeBuffer(globalsOpaqueBuf, 0, globalsScratch);
      globalsU32[4] = 0;
      device.queue.writeBuffer(globalsBlendBuf, 0, globalsScratch);

      const words = scene.instances.words;
      const fwords = new Float32Array(words.buffer, words.byteOffset, words.length);
      panels.begin();
      let slots = 0;
      for (let i = 17; i < count * INSTANCE_WORDS; i += INSTANCE_WORDS) {
        if (words[i] === KIND_BACKDROP_BLUR) slots += 2;
        if (words[i] === KIND_LAYER_END) slots++;
      }
      const bytes = slots * postStride;
      if (bytes > (postParamsBuf?.size ?? 0)) {
        postParamsBuf?.destroy();
        postParamsBuf = createStorage(bytes);
        postParamsGroup = device.createBindGroup({
          layout: postParamsBgl,
          entries: [{ binding: 0, resource: { buffer: postParamsBuf, size: POST_BYTES } }],
        });
      }

      const encoder = device.createCommandEncoder();
      const targetStack = [{ tex: mainTex, clear: true, opacity: 1.0, start: 0 }];
      let mainCleared = false;
      let postSlot = 0;

      function post(src, dst, mode, opacity, panel) {
        const offset = postSlot++ * postStride;
        postF32[POST.src_w] = src.width;
        postF32[POST.src_h] = src.height;
        if (panel) {
          postU32.set(words.subarray(panel.at, panel.at + 8), POST.x);
          postU32.set(words.subarray(panel.at + 24, panel.at + 28), POST.clip_l);
          postF32[POST.origin_x] = panel.x;
          postF32[POST.origin_y] = panel.sy;
          postU32[POST.radius] = panel.radius;
          postU32[POST.clip_flags] = words[panel.at + 30] & ~15;
        }
        postF32[POST.scale] = frame.scale;
        postF32[POST.opacity] = opacity;
        postU32[POST.mode] = mode;
        device.queue.writeBuffer(postParamsBuf, offset, postScratch);
        const group = device.createBindGroup({
          layout: postBgl,
          entries: [
            { binding: POST.src, resource: src.createView() },
            { binding: POST.taps, resource: mode === 2 ? layerSampler : blurSampler },
          ],
        });
        const pass = encoder.beginRenderPass({
          colorAttachments: [{ view: dst.createView(), loadOp: mode === 0 ? 'clear' : 'load', storeOp: 'store' }],
        });
        if (mode === 0) pass.setScissorRect(0, 0, panel.w, panel.ey - panel.sy);
        if (mode === 1) pass.setScissorRect(panel.x, panel.y, panel.w, panel.h);
        pass.setPipeline(mode === 0 ? pipePostReplace : pipePostBlend);
        pass.setBindGroup(0, group);
        pass.setBindGroup(1, postParamsGroup, [offset]);
        pass.draw(3);
        pass.end();
      }

      function drawRange(start, end) {
        const active = targetStack[targetStack.length - 1];
        const isMain = active.tex === mainTex;
        const loadColor = isMain ? (mainCleared ? 'load' : 'clear') : (active.clear ? 'clear' : 'load');
        if (isMain) mainCleared = true;
        active.clear = false;

        const clearColor = isMain
          ? { r: frame.bg[0], g: frame.bg[1], b: frame.bg[2], a: 1.0 }
          : { r: 0, g: 0, b: 0, a: 0 };

        const pass = encoder.beginRenderPass({
          colorAttachments: [{
            view: active.tex.createView(),
            loadOp: loadColor,
            storeOp: 'store',
            clearValue: clearColor,
          }],
          depthStencilAttachment: {
            view: depthTex.createView(),
            depthLoadOp: 'clear',
            depthStoreOp: 'store',
            depthClearValue: 1.0,
          },
        });
        const span = end - start;
        if (span > 0) {
          pass.setPipeline(pipeOpaque);
          pass.setBindGroup(0, bgOpaque);
          pass.draw(4, span, 0, start);

          pass.setPipeline(pipeBlend);
          pass.setBindGroup(0, bgBlend);
          pass.draw(4, span, 0, start);
        }
        pass.end();
      }

      let batchStart = 0;
      let flattened = 0;
      for (let i = 0; i < count; i++) {
        const base = i * INSTANCE_WORDS;
        const kind = words[base + 17];
        if (kind !== KIND_BACKDROP_BLUR && kind !== KIND_LAYER && kind !== KIND_LAYER_END) {
          continue;
        }
        const active = targetStack[targetStack.length - 1];
        if (i > batchStart || active.clear) drawRange(batchStart, i);
        if (kind === KIND_BACKDROP_BLUR) {
          const panel = panels.panel(scene, fwords, active.start, base, texW, texH);
          if (panel) {
            const region = { texture: active.tex, origin: [panel.x, panel.y] };
            const crop = { texture: panel.texture };
            const size = [panel.w, panel.h, 1];
            if (panel.hit) {
              encoder.copyTextureToTexture(crop, region, size);
            } else {
              post(active.tex, panel.texture, 0, 0, panel);
              post(panel.texture, active.tex, 1, 0, panel);
              encoder.copyTextureToTexture(region, crop, size);
            }
          }
        } else if (kind === KIND_LAYER) {
          if (targetStack.length <= 4) {
            const index = targetStack.length - 1;
            const tex = layerTexs[index] ??= colorTexture(texW, texH);
            targetStack.push({ tex, clear: true, opacity: fwords[base + 18], start: base + INSTANCE_WORDS });
          } else {
            flattened++;
          }
        } else if (flattened) {
          flattened--;
        } else if (targetStack.length > 1) {
          const finished = targetStack.pop();
          post(finished.tex, targetStack[targetStack.length - 1].tex, 2, finished.opacity);
        }
        batchStart = i + 1;
      }

      if (batchStart < count || !mainCleared) {
        drawRange(batchStart, count);
      }

      panels.end();
      const swapTex = context.getCurrentTexture();
      encoder.copyTextureToTexture(
        { texture: mainTex },
        { texture: swapTex },
        [Math.min(texW, swapTex.width), Math.min(texH, swapTex.height), 1],
      );
      device.queue.submit([encoder.finish()]);
    },
  };
}
