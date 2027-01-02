const utf8 = new TextEncoder();
const digest = value => typeof value === 'string' && /^[a-f0-9]{64}$/.test(value);
const access = new Map([
  ['Texture', ['sample', 'fetch']], ['Sampler', ['sampler']],
  ['ReadBuffer', ['read']], ['WriteBuffer', ['write']], ['AtomicBuffer', ['atomic']],
]);

export async function sha256(bytes) {
  const hash = new Uint8Array(await crypto.subtle.digest('SHA-256', bytes));
  return Array.from(hash, byte => byte.toString(16).padStart(2, '0')).join('');
}

const index = (i, length) => Number.isSafeInteger(i) && i >= 0 && i < length;
const positive = n => Number.isSafeInteger(n) && n > 0;
const tuple = (row, n) => Array.isArray(row) && row.length === n;

// Text ranges end on UTF-8 boundaries. A binary consumer supplies its decoded
// instruction boundaries, with the module header excluded.
export function validateSourceMap({ entry, frames, sites, origins, source }, inputs, target, boundaries) {
  function valid(file, start, end, line, column) {
    return index(file, inputs.length) && index(start, end) && positive(end) && positive(line) && positive(column);
  }
  if (!Array.isArray(frames) || !frames.length || !Array.isArray(sites) || !Array.isArray(origins)) {
    throw Error(`Missing ${target} source map`);
  }
  for (let i = 0; i < frames.length; i++) {
    if (!tuple(frames[i], 4)) throw Error(`Invalid ${target} call frame`);
    const [stack, parent, decl, call] = frames[i];
    if (typeof stack !== 'string' || !stack || !tuple(decl, 5) || !valid(...decl) ||
        (i === 0 ? parent !== null || call !== null : !index(parent, i) || !tuple(call, 5) || !valid(...call))) {
      throw Error(`Invalid ${target} call frame`);
    }
    // Both the label and the link must describe the immediate caller. A
    // link to an earlier ancestor would silently omit an inlined call.
    const split = stack.lastIndexOf(' -> ');
    if (i === 0 ? stack !== entry :
        split < 1 || split + 4 === stack.length || stack.slice(0, split) !== frames[parent][0]) {
      throw Error(`Invalid ${target} caller for ${stack}`);
    }
  }
  for (const site of sites) {
    if (!tuple(site, 7) || !index(site[0], frames.length) || !valid(site[1], site[2], site[3], site[4], site[5]) ||
        typeof site[6] !== 'boolean') throw Error(`Invalid ${target} source site`);
  }
  let end = 0;
  const bytes = boundaries ? null : utf8.encode(source);
  const boundary = at => boundaries ? boundaries.has(at) : at <= bytes.length && (bytes[at] & 0xc0) !== 0x80;
  for (const row of origins) {
    if (!tuple(row, 3) || !index(row[0], row[1]) || !positive(row[1]) || end > row[0] ||
        !index(row[2], sites.length) || !boundary(row[0]) || !boundary(row[1])) {
      throw Error(`Invalid ${target} source range`);
    }
    end = row[1];
  }
}

function reflect(stage, inputs) {
  const { entry, fields, ports, uses, push_bytes, source } = stage ?? {};
  if (!entry || typeof entry !== 'string' || !source || typeof source !== 'string' ||
      !Array.isArray(fields) || !Array.isArray(ports) || !Array.isArray(uses) ||
      fields.length * Uint32Array.BYTES_PER_ELEMENT !== push_bytes) {
    throw Error('Invalid WebGPU stage or push size');
  }
  const names = new Set();
  for (const field of fields) {
    if (!Array.isArray(field) || field.length !== 2 || typeof field[0] !== 'string' || !field[0] ||
        names.has(field[0]) || !(access.has(field[1]) || ['u32', 'i32', 'f32'].includes(field[1]))) {
      throw Error('Invalid WebGPU field');
    }
    names.add(field[0]);
  }
  for (const use of uses) {
    if (!Array.isArray(use) || use.length !== 2 || !Number.isInteger(use[0]) ||
        !access.get(fields[use[0]]?.[1])?.includes(use[1])) throw Error('Invalid WebGPU resource use');
  }
  for (const port of ports) {
    if (!Array.isArray(port) || port.length !== 4 || !['in', 'out'].includes(port[0]) ||
        typeof port[1] !== 'string' || !['f32', 'u32', 'i32', 'bool'].includes(port[2]) ||
        !Number.isInteger(port[3]) || port[3] < 1 || port[3] > 4) throw Error('Invalid WebGPU stage port');
  }
  validateSourceMap(stage, inputs, 'WebGPU');
  return JSON.stringify({ entry, fields, ports, uses, push_bytes });
}

export async function validatePair(pair) {
  if (pair?.product !== 'web' || !digest(pair.interface) || !digest(pair.edition)) {
    throw Error('Invalid WebGPU profile, interface or edition digest');
  }
  if (!Array.isArray(pair.inputs) || !pair.inputs.length) throw Error('Missing WebGPU inputs');
  const paths = new Set();
  for (const row of pair.inputs) {
    if (!Array.isArray(row) || row.length !== 3 || typeof row[0] !== 'string' || !row[0] ||
        paths.has(row[0]) || typeof row[1] !== 'string' || !row[1] || !digest(row[2])) {
      throw Error('Invalid WebGPU input identity');
    }
    paths.add(row[0]);
  }
  const wire = ['web', reflect(pair.vertex, pair.inputs), reflect(pair.fragment, pair.inputs)].join('\n');
  if (await sha256(utf8.encode(wire)) !== pair.interface) throw Error('WebGPU interface digest mismatch');
  return pair.interface;
}

// Compilation messages use UTF-16 code units. Only intersecting target bytes have a source.
export function shaderLocation(stage, inputs, { offset, length, lineNum, linePos }) {
  const split = i => stage.source.charCodeAt(i) >= 0xdc00 && stage.source.charCodeAt(i) <= 0xdfff;
  if (!positive(lineNum) || (linePos !== undefined && !positive(linePos)) ||
      !index(offset, stage.source.length) || !Number.isSafeInteger(length) ||
      length < 0 || offset + length > stage.source.length || split(offset) || split(offset + length)) return null;
  const start = utf8.encode(stage.source.slice(0, offset)).length;
  const end = start + Math.max(1, utf8.encode(stage.source.slice(offset, offset + length)).length);
  return shaderByteLocation(stage, inputs, start, end);
}

export function shaderByteLocation(stage, inputs, start, end) {
  if (!index(start, end) || !positive(end)) return null;
  const row = stage.origins.find(([a, b]) => a < end && start < b);
  if (!row) return null;
  const [frame, file, first, limit, line, column, generated] = stage.sites[row[2]];
  const span = ([input, start, end, line, column]) => ({ path: inputs[input][0], start, end, line, column });
  const calls = [];
  for (let f = frame; f !== null; f = stage.frames[f][1]) {
    const [stack, , declaration, call] = stage.frames[f];
    calls.push({ stack, declaration: span(declaration), call: call && span(call) });
  }
  return { ...span([file, first, limit, line, column]), generated, calls };
}

function diagnostic(stage, inputs, message) {
  const site = shaderLocation(stage, inputs, message);
  const at = p => `${p.path}:${p.line}:${p.column}`;
  const location = site ? `${site.calls[0].stack} at ${at(site)}${site.generated ? ' (generated)' : ''}` : 'Generated WGSL';
  const callers = site ? site.calls.filter(f => f.call).map(f => `\n  called from ${at(f.call)}`).join('') : '';
  return `${location} (${stage.entry} ${message.lineNum}:${message.linePos}): ${message.message}${callers}`;
}

// Copy the receipt before the first await. An editor may reuse the event
// object for its next save while this pair is still in flight.
function editReceipt(pass, event) {
  if (event === undefined) return;
  const receipt = event?.payload;
  if (event?.v !== 2 || event.kind !== 'event' || event.subject?.kind !== 'dev' ||
      event.subject.gpu !== `${pass}.gpu.json` || receipt?.state !== 'published' ||
      !['cache', 'local'].includes(receipt.origin) ||
      !digest(receipt.edition) || !digest(receipt.sha256) || !digest(receipt.compiler) ||
      !Number.isSafeInteger(receipt.elapsed_ns) || receipt.elapsed_ns < 0) {
    throw Error(`Expected a published GPU edit for ${pass}`);
  }
  const phases = Object.freeze({ ...receipt.phases_ns });
  const required = ['gpu_capture', 'gpu_cache', 'gpu_output'];
  const allowed = new Set(required);
  if (receipt.origin === 'local') {
    required.push('gpu_process');
    for (const phase of ['decode', 'check', 'lower', 'link', 'emit', 'process', 'publish']) {
      allowed.add('gpu_' + phase);
    }
  }
  const rows = Object.entries(phases);
  if (required.some(key => !Object.hasOwn(phases, key)) ||
      rows.some(([key, ns]) => !allowed.has(key) || !Number.isSafeInteger(ns) || ns < 0) ||
      rows.reduce((sum, [, ns]) => sum + ns, 0) !== receipt.elapsed_ns) {
    throw Error(`Invalid compiler phases for ${pass}`);
  }
  return { edition: receipt.edition, build: Object.freeze({
    artifact: receipt.sha256, compiler: receipt.compiler, origin: receipt.origin,
    elapsedNs: receipt.elapsed_ns, phasesNs: phases,
  }) };
}

async function readPair(url, pass, receipt, signal, initial) {
  const response = await fetch(url, { signal, cache: initial ? 'default' : 'no-store' });
  if (!response.ok) throw Error(`Failed to fetch ${url}: ${response.status}`);
  let pair;
  if (receipt) {
    const data = await response.arrayBuffer();
    if (await sha256(data) !== receipt.build.artifact) throw Error(`${pass} artifact changed before reload`);
    pair = JSON.parse(new TextDecoder('utf-8', { fatal: true }).decode(data));
    if (pair.edition !== receipt.edition) throw Error(`${pass} edition changed before reload`);
  } else {
    pair = await response.json();
  }
  signal.throwIfAborted();
  await validatePair(pair);
  return pair;
}

// Only pipelines activated by this device can be reused. reload has already checked
// the interface, the input cohort and any compiler receipts, including on undo.
async function compile(device, spec, pass, pair, previous, prior) {
  if (prior && prior.modules.vertex.source === pair.vertex.source &&
      prior.modules.fragment.source === pair.fragment.source) {
    return { host: previous.host, ...prior, rebuilt: Object.freeze([]), restored: true };
  }
  const modules = {};
  const rebuilt = [];
  function stage(key) {
    const { entry, source } = pair[key];
    let module = previous?.modules[key].module;
    if (!module || source !== previous.modules[key].source) {
      module = device.createShaderModule({ label: entry, code: source });
      rebuilt.push(key);
    }
    modules[key] = { source, module };
    return { module, entryPoint: entry };
  }
  try {
    let host, work, validation;
    device.pushErrorScope('validation');
    try {
      host = previous?.host ?? spec.bindings(device, pair);
      const vertex = stage('vertex');
      const fragment = stage('fragment');
      if (rebuilt.length) {
        const plans = spec.pipelines(host.layout, vertex, fragment);
        work = Promise.all(Object.entries(plans).map(async ([name, descriptor]) =>
          [name, await device.createRenderPipelineAsync(descriptor)]));
      }
    } finally {
      // Error scopes are device-wide stacks. Pop before yielding to a concurrent edit.
      validation = device.popErrorScope();
    }
    const [compiled, error] = await Promise.all([work, validation]);
    if (error) throw Error(error.message);
    const pipelines = compiled ? Object.fromEntries(compiled) : previous.pipelines;
    return { host, modules, pipelines, rebuilt: Object.freeze(rebuilt) };
  } catch (error) {
    const problems = [];
    for (const [key, { module }] of Object.entries(modules)) {
      const info = await module.getCompilationInfo();
      for (const message of info.messages) {
        if (message.type === 'error') problems.push(diagnostic(pair[key], pair.inputs, message));
      }
    }
    throw Error(`${pass} ${pair.vertex.entry} + ${pair.fragment.entry}: ${problems.join('\n') || error.message}`, { cause: error });
  }
}

export function mixedSource(inputs) {
  const seen = new Map();
  for (const { inputs: sources } of Object.values(inputs)) {
    for (const [path, , hash] of sources) {
      if (seen.has(path) && seen.get(path) !== hash) return path;
      seen.set(path, hash);
    }
  }
}

let nextDevice = 0;

// The two passes share helpers. A reload is one transaction even when the edited file
// is used by both passes. A failed or superseded request cannot publish a partial set.
export async function createShaders(device, base, specs, lifetime) {
  const generation = ++nextDevice;
  const retiring = new Set();
  const prior = new Map();
  let active, pending, request, closed = false, submission = 0;

  function withdraw() {
    const old = pending;
    pending = null;
    old?.selected?.(false);
  }

  function close() {
    closed = true;
    lifetime?.removeEventListener('abort', close);
    request?.abort();
    withdraw();
    active = null;
    retiring.clear();
    prior.clear();
  }
  lifetime?.throwIfAborted();
  lifetime?.addEventListener('abort', close);
  device.lost.then(close);

  async function reload(events, editSignal, selected) {
    editSignal?.throwIfAborted();
    if (closed) throw new DOMException('WebGPU device closed', 'AbortError');
    request?.abort(new DOMException('Superseded shader edit', 'AbortError'));
    withdraw();
    const job = request = new AbortController();
    const signal = editSignal ? AbortSignal.any([job.signal, editSignal]) : job.signal;
    if (editSignal) {
      // A newer compiler failure or an incomplete shared edit can cancel a
      // request after it was prepared but before the next animation frame.
      signal.addEventListener('abort', () => {
        if (job === request) withdraw();
      }, { once: true });
    }
    const requested = performance.now();
    const names = Object.keys(events ?? specs);
    if (!names.length || names.some(name => !Object.hasOwn(specs, name) || (events && !events[name]))) {
      throw Error('Expected GPU edits keyed by shader pass');
    }
    try {
      const receipts = new Map(names.map(name => [name, editReceipt(name, events?.[name])]));
      // Include retained passes, even after their first-use notices have been consumed.
      const compilers = Object.keys(specs).map(name => receipts.has(name) ?
        receipts.get(name)?.build.compiler : active[name].compiler);
      if (new Set(compilers.filter(Boolean)).size > 1) {
        throw Error('Mixed GPU compiler versions. Restart both watchers together.');
      }
      // Studio sends a complete candidate on every save. An unchanged sibling
      // already on this device needs no network round trip, JSON decode or GPU
      // work. Compare against active only. A superseded pending set never counts.
      const updates = names.filter(name => {
        const receipt = receipts.get(name);
        const live = active?.[name];
        return !receipt || !live || live.compiler !== receipt.build.compiler ||
          live.artifact !== receipt.build.artifact || live.edition !== receipt.edition;
      });
      // An explicit refresh of the current selection still verifies its files.
      const fetches = updates.length ? updates : names;
      const loaded = await Promise.all(fetches.map(async name => {
        const pair = await readPair(`${base}/${name}.json`, name, receipts.get(name), signal, !active);
        if (active && active[name].key !== pair.interface) {
          throw Error(`${name} interface changed. Rebuild the host and reload the page.`);
        }
        return [name, pair];
      }));
      signal.throwIfAborted();
      const conflict = mixedSource({ ...active, ...Object.fromEntries(loaded) });
      if (conflict) throw Error(`Mixed shader sources at ${conflict}. Rebuild and reload the affected passes together.`);
      const next = { ...active };
      const edits = {};
      await Promise.all(loaded.map(async ([name, pair]) => {
        const previous = active?.[name];
        const compiling = performance.now();
        const built = await compile(device, specs[name], name, pair, previous, prior.get(name));
        const first = {
          pass: name, generation, edition: pair.edition, interface: pair.interface,
          requested, compiling, ready: performance.now(), rebuilt: built.rebuilt,
        };
        const receipt = receipts.get(name);
        if (built.restored) first.restored = true;
        if (receipt) first.build = receipt.build;
        const before = new Map(previous?.inputs.map(([path, , hash]) => [path, hash]));
        const changed = [];
        for (const [path, , hash] of pair.inputs) {
          if (before.get(path) !== hash) changed.push(path);
          before.delete(path);
        }
        first.changed = Object.freeze(changed.concat([...before.keys()]));
        edits[name] = Object.freeze(first);
        const { compiler, artifact } = receipt?.build ?? {};
        if (!previous || built.pipelines !== previous.pipelines || previous.edition !== pair.edition ||
            (receipt && (compiler !== previous.compiler || artifact !== previous.artifact))) {
          next[name] = { ...built, compiler, artifact, inputs: pair.inputs, key: pair.interface, edition: pair.edition, first };
        }
      }));
      signal.throwIfAborted();
      if (!active || names.some(name => next[name] !== active[name])) {
        pending = { programs: next, selected };
      } else {
        selected?.(true);
      }
      return edits;
    } catch (error) {
      signal.throwIfAborted();
      throw error;
    }
  }

  try {
    await reload();
  } catch (error) {
    close();
    throw error;
  }
  active = pending.programs;
  pending = null;
  return {
    bindings: Object.fromEntries(Object.entries(active).map(([name, state]) => [name, state.host])),
    reload, close,
    get ready() { return !!pending; },
    beginFrame(panels) {
      if (pending) {
        const previous = active;
        const { programs, selected } = pending;
        active = programs;
        pending = null;
        // Save one previous program per changed pass. Keep no input hashes, receipts,
        // frame state or source maps. A map-only edit leaves the undo slot intact.
        const swapped = Object.keys(active).filter(key => active[key].pipelines !== previous[key].pipelines);
        for (const key of swapped) {
          const { modules, pipelines } = previous[key];
          prior.set(key, { modules, pipelines });
        }
        if (swapped.length) {
          const retire = () => retiring.delete(previous);
          retiring.add(previous);
          device.queue.onSubmittedWorkDone().then(retire, retire);
          panels.trim();
        }
        selected?.(true);
      }
      return active;
    },
    // Called after queue.submit. A frame without a post draw must not consume its notice.
    submitted(scene, post) {
      submission++;
      if (!scene?.first && !post?.first) return;
      const notices = [];
      for (const state of [scene, post]) {
        if (!state?.first) continue;
        notices.push({ ...state.first, submission });
        state.first = null;
      }
      return notices;
    },
  };
}
