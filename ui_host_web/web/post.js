function bindings(device, { vertex, fragment }) {
  if (vertex.fields.length) throw Error('Post vertex stage must have no bindings');
  const required = new Map([
    ['src', 'Texture'], ['taps', 'Sampler'],
    ...['clip_flags', 'mode', 'radius'].map(name => [name, 'u32']),
    ...['bl', 'br', 'clip_b', 'clip_l', 'clip_r', 'clip_t', 'height', 'opacity', 'origin_x',
      'origin_y', 'scale', 'src_h', 'src_w', 'tl', 'tr', 'width', 'x', 'y'].map(name => [name, 'f32']),
  ]);
  const word = Object.create(null);
  for (const [i, field] of fragment.fields.entries()) {
    const [name, type] = field;
    if (field.length !== 2 || !required.has(name) || required.get(name) !== type) {
      throw Error(`Unexpected post binding ${name} (${type}) at word ${i}`);
    }
    word[name] = i;
    required.delete(name);
  }
  if (required.size) throw Error(`Missing post bindings: ${[...required.keys()].join(', ')}`);
  const bytes = fragment.fields.length * Uint32Array.BYTES_PER_ELEMENT;
  const visibility = GPUShaderStage.FRAGMENT;
  const source = device.createBindGroupLayout({
    entries: [
      { binding: word.src, visibility, texture: { sampleType: 'float' } },
      { binding: word.taps, visibility, sampler: { type: 'filtering' } },
    ],
  });
  const params = device.createBindGroupLayout({
    entries: [{ binding: 0, visibility,
      buffer: { type: 'read-only-storage', hasDynamicOffset: true, minBindingSize: bytes } }],
  });
  const layout = device.createPipelineLayout({ bindGroupLayouts: [source, params] });
  return { word, bytes, source, params, layout };
}

function signature({ vertex, fragment, interface: abi, edition }) {
  for (const stage of [vertex, fragment]) {
    if (!stage?.entry || typeof stage.entry !== 'string' || typeof stage.source !== 'string' ||
        !stage.source || !Array.isArray(stage.fields)) throw Error('Invalid WebGPU post stage');
  }
  if (abi !== undefined || edition !== undefined) {
    if (![abi, edition].every(id => typeof id === 'string' && /^[a-f0-9]{64}$/.test(id))) {
      throw Error('Invalid WebGPU post interface or edition digest');
    }
  }
  return JSON.stringify([abi, vertex.entry, vertex.fields, fragment.entry, fragment.fields]);
}

function diagnostic(stage, message) {
  const { offset, length, lineNum, linePos } = message;
  let site;
  if (lineNum && stage.origins) {
    const utf8 = new TextEncoder();
    const start = utf8.encode(stage.source.slice(0, offset)).length;
    const end = start + Math.max(1, utf8.encode(stage.source.slice(offset, offset + length)).length);
    site = stage.origins.find(([a, b]) => a < end && start < b)?.[2];
  }
  return `${site || 'Generated WGSL'} (${stage.entry} ${lineNum}:${linePos}): ${message.message}`;
}

async function pipelines(device, pair, layout, format, premulBlend) {
  const modules = [];
  function stage(input) {
    const module = device.createShaderModule({ label: input.entry, code: input.source });
    modules.push([input, module]);
    return { module, entryPoint: input.entry };
  }
  try {
    let both, validation;
    device.pushErrorScope('validation');
    try {
      const vertex = stage(pair.vertex);
      const fragment = stage(pair.fragment);
      const pipeline = (label, blend) => device.createRenderPipelineAsync({
        label, layout, vertex, fragment: { ...fragment, targets: [{ format, blend }] },
        primitive: { topology: 'triangle-list' },
      });
      both = Promise.all([pipeline('post-replace'), pipeline('post-blend', premulBlend)]);
    } finally {
      validation = device.popErrorScope();
    }
    const [[replace, blend], error] = await Promise.all([both, validation]);
    if (error) throw Error(error.message);
    return { replace, blend };
  } catch (error) {
    const problems = [];
    for (const [input, module] of modules) {
      const info = await module.getCompilationInfo();
      for (const message of info.messages) {
        if (message.type === 'error') problems.push(diagnostic(input, message));
      }
    }
    throw Error(`Post ${pair.vertex.entry} + ${pair.fragment.entry}: ${problems.join('\n') || error.message}`, { cause: error });
  }
}

export async function createPost(device, format, premulBlend, url, signal) {
  let request, active, pending, host, expected;
  let closed = false;
  const retiring = new Set();

  function close() {
    closed = true;
    signal?.removeEventListener('abort', close);
    request?.abort();
    pending = active = null;
    retiring.clear();
  }
  signal?.throwIfAborted();
  signal?.addEventListener('abort', close);
  device.lost.then(close);

  async function reload() {
    if (closed) throw new DOMException('WebGPU device closed', 'AbortError');
    request?.abort(new DOMException('Superseded post edit', 'AbortError'));
    pending = null;
    request = new AbortController();
    const { signal } = request;
    const requested = performance.now();
    try {
      const response = await fetch(url, { signal, cache: active ? 'no-store' : 'default' });
      if (!response.ok) throw Error(`Failed to fetch ${url}: ${response.status}`);
      const pair = await response.json();
      signal.throwIfAborted();
      const key = signature(pair);
      if (!host) {
        host = bindings(device, pair);
        expected = key;
      } else if (key !== expected) {
        throw Error('Post interface changed. Rebuild the host and reload the page.');
      }
      const compiling = performance.now();
      const next = await pipelines(device, pair, host.layout, format, premulBlend);
      signal.throwIfAborted();
      const first = { edition: pair.edition, interface: pair.interface, requested, compiling, ready: performance.now() };
      pending = { ...next, first };
      return { ...first };
    } catch (error) {
      signal.throwIfAborted();
      throw error;
    }
  }

  await reload();
  active = pending;
  pending = null;
  return {
    ...host, reload, close,
    get ready() { return !!pending; },
    beginFrame(panels) {
      if (pending) {
        const previous = active;
        const retire = () => retiring.delete(previous);
        retiring.add(previous);
        device.queue.onSubmittedWorkDone().then(retire, retire);
        active = pending;
        pending = null;
        panels.trim();
      }
      return active;
    },
  };
}
