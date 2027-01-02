// WebGPU renderer for the linked Hirsel opaque, scene and post pairs.
// Implements early-Z opaque pre-pass, translucent painter's pass, Windfoil GPU glyph curves,
// bilinear images, multi-pass BackdropBlur frosted glass, and offscreen KIND_LAYER group opacity.

import { Backdrops } from './presenter.js';
import { postShader } from './post.js';
import { createShaders } from './shader.js';

const KIND_LAYER = 8;
const KIND_LAYER_END = 9;
const KIND_BACKDROP_BLUR = 11;
const INSTANCE_WORDS = 32;

function align16(n) {
  return Math.max(16, (n + 15) & ~15);
}

function sceneBindings(device, { vertex, fragment }, opaque) {
  const { VERTEX, FRAGMENT } = GPUShaderStage;
  const stages = opaque ? VERTEX : VERTEX | FRAGMENT;
  // The opaque fragment consumes only the interpolator. Both pipelines
  // still share the same first six words of the draw parameters.
  const paramsStage = opaque ? vertex : fragment;
  if (opaque && (fragment.fields.length || fragment.uses.length || fragment.push_bytes)) {
    throw Error('Opaque fragment must not access draw buffers');
  }
  const resources = opaque ? ['instances'] : ['instances', 'outlines', 'images'];
  const required = new Map([
    ['width', 'f32'], ['height', 'f32'], ['scale', 'f32'], ['depth_scale', 'f32'],
    ['opaque_pass', 'u32'], ...resources.map(name => [name, 'ReadBuffer']),
  ]);
  const word = Object.create(null);
  for (const [i, [name, type]] of paramsStage.fields.entries()) {
    if (required.get(name) !== type) throw Error(`Unexpected scene binding ${name} (${type}) at word ${i}`);
    word[name] = i;
    required.delete(name);
  }
  if (required.size) throw Error(`Missing scene bindings: ${[...required.keys()].join(', ')}`);
  if (vertex.fields.length > paramsStage.fields.length ||
      vertex.fields.some(([name, type], i) => word[name] !== i || paramsStage.fields[i][1] !== type)) {
    throw Error('Scene stages disagree on shared parameters');
  }
  const uses = new Map();
  for (const [stage, visibility] of [[vertex, VERTEX], [fragment, FRAGMENT]]) {
    for (const [i, access] of stage.uses) {
      if (access !== 'read' || stage.fields[i]?.[1] !== 'ReadBuffer') throw Error('Invalid scene buffer access');
      uses.set(i, (uses.get(i) ?? 0) | visibility);
    }
  }
  if (uses.get(word.instances) !== stages || resources.some(name => !uses.has(word[name]))) {
    throw Error('Missing scene buffer access');
  }
  const buffers = device.createBindGroupLayout({
    entries: [...uses].map(([binding, visibility]) => ({ binding, visibility, buffer: { type: 'read-only-storage' } })),
  });
  const params = device.createBindGroupLayout({
    entries: [{ binding: 0, visibility: stages,
      buffer: { type: 'read-only-storage', minBindingSize: paramsStage.push_bytes } }],
  });
  const layout = device.createPipelineLayout({ bindGroupLayouts: [buffers, params] });
  return { word, bytes: paramsStage.push_bytes, buffers, params, layout };
}

function sceneShader(format, blend) {
  const opaque = blend === undefined;
  return {
    bindings: (device, pair) => sceneBindings(device, pair, opaque),
    pipelines(layout, vertex, fragment) {
      const draw = {
        label: opaque ? 'scene-opaque' : 'scene-blend', layout, vertex,
        fragment: { ...fragment, targets: [{ format, blend }] },
        primitive: { topology: 'triangle-strip' },
        depthStencil: { format: 'depth32float', depthWriteEnabled: opaque, depthCompare: 'less-equal' },
      };
      return { draw };
    },
  };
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

  const premulBlend = {
    color: { srcFactor: 'one', dstFactor: 'one-minus-src-alpha', operation: 'add' },
    alpha: { srcFactor: 'one', dstFactor: 'one-minus-src-alpha', operation: 'add' },
  };

  const shaders = await createShaders(device, shaderBaseUrl, {
    scene: sceneShader(format, premulBlend),
    opaque: sceneShader(format),
    post: postShader(format, premulBlend),
  }, signal);
  const { scene: scenePass, opaque: opaquePass, post: postPass } = shaders.bindings;
  const { word: POST, bytes: POST_BYTES } = postPass;
  const { word: SCENE, bytes: SCENE_BYTES } = scenePass;
  // Both draws use the same scratch view. The opaque layout is its reflected prefix.
  if (Object.entries(opaquePass.word).some(([name, i]) => SCENE[name] !== i)) {
    throw Error('Opaque and scene passes disagree on shared parameters');
  }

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
  const globalsOpaqueBuf = createStorage(SCENE_BYTES);
  const globalsBlendBuf = createStorage(SCENE_BYTES);
  const globals = (layout, buffer) => device.createBindGroup({
    layout, entries: [{ binding: 0, resource: { buffer } }],
  });
  const bgOpaque = globals(opaquePass.params, globalsOpaqueBuf);
  const bgBlend = globals(scenePass.params, globalsBlendBuf);
  const opaqueGroup = () => device.createBindGroup({
    layout: opaquePass.buffers,
    entries: [{ binding: opaquePass.word.instances, resource: { buffer: instBuf } }],
  });
  let opaqueBuffers = opaqueGroup();

  function sceneGroup() {
    return device.createBindGroup({
      layout: scenePass.buffers,
      entries: [
        { binding: SCENE.instances, resource: { buffer: instBuf } },
        { binding: SCENE.outlines, resource: { buffer: outlineBuf } },
        { binding: SCENE.images, resource: { buffer: imageBuf } },
      ],
    });
  }
  let sceneBuffers = sceneGroup();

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
  function sync(cur, region, traffic) {
    const changes = region.take();
    const need = align16(region.length * 4);
    if (cur.size >= need) {
      for (const [start, end] of changes) {
        device.queue.writeBuffer(cur, start * 4, region.words, start, end - start);
        if (traffic) {
          traffic.writes++;
          if (start === 0 && end === region.length) traffic.fullBytes += end * 4;
          else traffic.changedBytes += (end - start) * 4;
        }
      }
      return cur;
    }
    cur.destroy();
    const grown = createStorage(align16(Math.max(need, cur.size * 2)));
    device.queue.writeBuffer(grown, 0, region.words, 0, region.length);
    if (traffic) {
      traffic.writes++;
      traffic.growthBytes += region.length * 4;
    }
    return grown;
  }

  function syncScene(scene, traffic) {
    const next = [sync(instBuf, scene.instances, traffic), sync(outlineBuf, scene.outlines, traffic),
      sync(imageBuf, scene.images, traffic)];
    if (next[0] === instBuf && next[1] === outlineBuf && next[2] === imageBuf) return;
    const movedInstances = next[0] !== instBuf;
    [instBuf, outlineBuf, imageBuf] = next;
    if (movedInstances) opaqueBuffers = opaqueGroup();
    sceneBuffers = sceneGroup();
  }

  const counters = {};
  const globalsScratch = new ArrayBuffer(SCENE_BYTES);
  const globalsF32 = new Float32Array(globalsScratch);
  const globalsU32 = new Uint32Array(globalsScratch);
  const postScratch = new ArrayBuffer(POST_BYTES);
  const postF32 = new Float32Array(postScratch);
  const postU32 = new Uint32Array(postScratch);

  return {
    backend: 'WebGPU',
    lost: device.lost,
    reloadShaders: shaders.reload,
    get shadersReady() { return shaders.ready; },
    dispose() {
      shaders.close();
      panels.trim();
      context.unconfigure();
      device.destroy();
    },

    render(scene, physW, physH) {
      // Acquire before selecting an edit or consuming the retained scene's changes.
      // An unconfigured canvas can fail synchronously before device.lost settles.
      let swapTex;
      try {
        swapTex = context.getCurrentTexture();
      } catch (error) {
        if (error?.name === 'InvalidStateError') return false;
        throw error;
      }
      const passes = shaders.beginFrame(panels);
      // A replacement may have lost its device before its first draw.
      if (!passes) return false;
      let drewScene = false;
      ensureTargets(physW, physH);
      const frame = scene.view;
      const count = scene.count;
      const words = scene.instances.words;
      let slots = 0;
      for (let i = 17; i < count * INSTANCE_WORDS; i += INSTANCE_WORDS) {
        if (words[i] === KIND_BACKDROP_BLUR) slots += 2;
        if (words[i] === KIND_LAYER_END) slots++;
      }
      let traffic;
      if ((count && (passes.scene.first || passes.opaque.first)) || (slots && passes.post.first)) {
        traffic = counters;
        traffic.writes = traffic.changedBytes = traffic.fullBytes = traffic.growthBytes = 0;
        traffic.copies = traffic.panelCopyBytes = 0;
      }
      syncScene(scene, traffic);

      const depthScale = 0.9 / Math.max(count + 2, 16);
      globalsF32[SCENE.width] = frame.width;
      globalsF32[SCENE.height] = frame.height;
      globalsF32[SCENE.scale] = frame.scale;
      globalsF32[SCENE.depth_scale] = depthScale;
      globalsU32[SCENE.opaque_pass] = 1;
      device.queue.writeBuffer(globalsOpaqueBuf, 0, globalsScratch);
      globalsU32[SCENE.opaque_pass] = 0;
      device.queue.writeBuffer(globalsBlendBuf, 0, globalsScratch);

      const fwords = new Float32Array(words.buffer, words.byteOffset, words.length);
      panels.begin();
      const bytes = slots * postStride;
      if (bytes > (postParamsBuf?.size ?? 0)) {
        postParamsBuf?.destroy();
        postParamsBuf = createStorage(bytes);
        postParamsGroup = device.createBindGroup({
          layout: postPass.params,
          entries: [{ binding: 0, resource: { buffer: postParamsBuf, size: POST_BYTES } }],
        });
      }

      const encoder = device.createCommandEncoder();
      const targetStack = [{ tex: mainTex, clear: true, opacity: 1.0, start: 0 }];
      let mainCleared = false;
      let postSlot = 0;

      function post(src, dst, mode, opacity, at, panel) {
        const offset = postSlot++ * postStride;
        postF32[POST.src_w] = src.width;
        postF32[POST.src_h] = src.height;
        if (panel || mode === 5) {
          postU32[POST.x] = words[at];
          postU32[POST.y] = words[at + 1];
          postU32[POST.width] = words[at + 2];
          postU32[POST.height] = words[at + 3];
          const radii = at + (mode === 5 ? 20 : 4);
          postU32[POST.tl] = words[radii];
          postU32[POST.tr] = words[radii + 1];
          postU32[POST.br] = words[radii + 2];
          postU32[POST.bl] = words[radii + 3];
        }
        if (mode === 5) {
          postU32[POST.origin_x] = words[at + 14];
          postU32[POST.origin_y] = words[at + 15];
          postU32[POST.clip_flags] = words[at + 28];
          postU32[POST.radius] = words[at + 29];
        } else if (panel) {
          postU32[POST.clip_l] = words[at + 24];
          postU32[POST.clip_t] = words[at + 25];
          postU32[POST.clip_r] = words[at + 26];
          postU32[POST.clip_b] = words[at + 27];
          postF32[POST.origin_x] = panel.x;
          postF32[POST.origin_y] = panel.sy;
          postU32[POST.radius] = panel.radius;
          postU32[POST.clip_flags] = words[at + 30] & ~15;
        }
        postF32[POST.scale] = frame.scale;
        postF32[POST.opacity] = opacity;
        postU32[POST.mode] = mode;
        device.queue.writeBuffer(postParamsBuf, offset, postScratch);
        const group = device.createBindGroup({
          layout: postPass.source,
          entries: [
            { binding: POST.src, resource: src.createView() },
            { binding: POST.taps, resource: mode === 2 || mode === 5 ? layerSampler : blurSampler },
          ],
        });
        const pass = encoder.beginRenderPass({
          colorAttachments: [{ view: dst.createView(), loadOp: mode === 0 ? 'clear' : 'load', storeOp: 'store' }],
        });
        if (mode === 0) pass.setScissorRect(0, 0, panel.w, panel.ey - panel.sy);
        if (mode === 1) pass.setScissorRect(panel.x, panel.y, panel.w, panel.h);
        pass.setPipeline(mode === 0 ? passes.post.pipelines.replace : passes.post.pipelines.blend);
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
          drewScene = true;
          pass.setPipeline(passes.opaque.pipelines.draw);
          pass.setBindGroup(0, opaqueBuffers);
          pass.setBindGroup(1, bgOpaque);
          pass.draw(4, span, 0, start);

          pass.setPipeline(passes.scene.pipelines.draw);
          pass.setBindGroup(0, sceneBuffers);
          pass.setBindGroup(1, bgBlend);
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
              post(active.tex, panel.texture, 0, 0, base, panel);
              post(panel.texture, active.tex, 1, 0, base, panel);
              encoder.copyTextureToTexture(region, crop, size);
            }
            if (traffic) {
              traffic.copies++;
              traffic.panelCopyBytes += panel.w * panel.h * 4;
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
          const mode = words[base + 28] ? 5 : 2;
          post(finished.tex, targetStack[targetStack.length - 1].tex, mode, finished.opacity, base);
        }
        batchStart = i + 1;
      }

      if (batchStart < count || !mainCleared) {
        drawRange(batchStart, count);
      }

      panels.end();
      const size = [Math.min(texW, swapTex.width), Math.min(texH, swapTex.height), 1];
      encoder.copyTextureToTexture({ texture: mainTex }, { texture: swapTex }, size);
      device.queue.submit([encoder.finish()]);
      const notices = shaders.submitted(
        drewScene && passes.scene, drewScene && passes.opaque, postSlot && passes.post,
      );
      if (notices) {
        notices[0].traffic = Object.freeze({
          ...traffic, writes: traffic.writes + 2 + postSlot, copies: traffic.copies + 1,
          sceneUniformBytes: 2 * globalsScratch.byteLength, postUniformBytes: postSlot * postScratch.byteLength,
          canvasCopyBytes: size[0] * size[1] * 4,
        });
      }
      return notices;
    },
  };
}
