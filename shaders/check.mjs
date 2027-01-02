import assert from 'node:assert/strict';
import { spawnSync } from 'node:child_process';
import { createHash } from 'node:crypto';
import { readFileSync } from 'node:fs';
import { pathToFileURL } from 'node:url';
import { shaderByteLocation, validatePair, validateSourceMap } from '../ui_host_web/web/shader.js';

const digest = data => createHash('sha256').update(data).digest('hex');
const member = name => readFileSync(new URL('../ui_host_web/' + name, import.meta.url));

export function current(inputs) {
  return inputs.every(([path, , hash]) => {
    try { return digest(member(path)) === hash; } catch { return false; }
  });
}

// Check the source coordinates against the same bytes whose digests we verified.
// The browser doesn't need to download the Hirsel sources to load a pipeline.
function checkSpans(pair, files) {
  const decoder = new TextDecoder('utf-8', { fatal: true });
  const lines = files.map(file => {
    const starts = [0];
    for (let i = 0; i < file.length; i++) if (file[i] === 10) starts.push(i + 1);
    return starts;
  });
  function slice([file, start, end, line, column]) {
    const src = files[file], starts = lines[file];
    assert.ok(start < end && end <= src.length && starts[line - 1] <= start &&
      start < (starts[line] ?? src.length), 'Invalid shader source span');
    const prefix = decoder.decode(src.subarray(starts[line - 1], start));
    assert.equal([...prefix].length + 1, column, 'Invalid shader source column');
    return decoder.decode(src.subarray(start, end));
  }
  for (const stage of [pair.vertex, pair.fragment]) {
    for (const [stack, , declaration, call] of stage.frames) {
      assert.equal(slice(declaration), stack.split(' -> ').at(-1).split('.').at(-1), 'Wrong shader declaration');
      if (call) assert.ok(slice(call).length);
    }
    for (const site of stage.sites) assert.ok(slice(site.slice(1)).length);
  }
}

const floats = (...names) => names.map(name => [name, 'f32']);
const words = (...names) => names.map(name => [name, 'u32']);
function postPair(metal) {
  const clip = floats('clip_l', 'clip_t', 'clip_r', 'clip_b');
  const origin = floats('origin_x', 'origin_y', 'scale', 'opacity');
  return [{
    entry: metal ? 'vs_main' : 'vs_vk',
    fields: [],
    ports: [['in', 'vertex', 'u32', 1], ['out', 'position', 'f32', 4], ['out', 'smooth0', 'f32', 2]],
    uses: [],
    push_bytes: 0,
  }, {
    entry: metal ? 'fs_main' : 'fs_vk',
    fields: [
      ['src', 'Texture'], ['taps', 'Sampler'],
      ...floats('src_w', 'src_h', 'x', 'y', 'width', 'height', 'tl', 'tr', 'br', 'bl'),
      ...(metal ? [...clip, ...origin, ...words('mode', 'radius', 'clip_flags')]
        : [...origin, ...words('mode', 'inset', 'clip_flags', 'radius'), ...clip]),
    ],
    ports: [['in', 'position', 'f32', 4], ['in', 'smooth0', 'f32', 2], ['out', 'color', 'f32', 4]],
    uses: [[0, 'sample'], [1, 'sampler']],
    push_bytes: metal ? 92 : 96,
  }];
}

// spirv-val numbers instructions from one, omitting the five-word header.
// The final boundary lets us map the last instruction and check half-open ranges.
function instructions(bytes) {
  assert.ok(bytes.length >= 20 && bytes.length % 4 === 0 && bytes.readUInt32LE(0) === 0x07230203,
    'Invalid SPIR-V module');
  assert.equal(bytes.readUInt32LE(4), 0x00010300, 'UI needs SPIR-V 1.3 for Vulkan 1.1');
  const offsets = new Set([20]);
  for (let at = 20; at < bytes.length;) {
    const size = 4 * bytes.readUInt16LE(at + 2);
    assert.ok(size && size <= bytes.length - at, 'Invalid SPIR-V instruction size');
    at += size;
    offsets.add(at);
  }
  return offsets;
}

function vulkanStage(stage, expected, inputs) {
  const { spirv, frames, sites, origins, ...shape } = stage;
  assert.deepEqual(shape, expected);
  const bytes = Buffer.from(spirv, 'base64');
  assert.equal(bytes.toString('base64'), spirv);
  validateSourceMap(stage, inputs, 'Vulkan', instructions(bytes));
  assert.ok(origins.length && sites.length, 'Empty Vulkan source map');
  for (const [at, end] of origins) {
    assert.equal(end, at + 4 * bytes.readUInt16LE(at + 2), 'Expected one instruction per Vulkan source range');
  }
  return bytes;
}

function validateSpirv(stage, bytes, inputs) {
  const result = spawnSync('spirv-val', ['--target-env', 'vulkan1.1', '-'], { input: bytes, encoding: 'utf8' });
  if (result.error) throw result.error;
  if (result.status === 0) return;
  const log = result.stderr + result.stdout;
  let message = `spirv-val failed for ${stage.entry} (${result.signal ?? result.status})\n${log}`;
  const match = /^error: line ([1-9]\d*):/m.exec(log);
  if (match) {
    const n = Number(match[1]);
    const offsets = [...instructions(bytes)];
    const site = shaderByteLocation(stage, inputs, offsets[n - 1], offsets[n]);
    if (site) {
      if (current(inputs)) {
        const at = p => `ui_host_web/${p.path}:${p.line}:${p.column}`;
        const what = site.generated ? 'generated operation' : 'expression';
        message += `\n${at(site)}: note: ${what} in ${site.calls[0].stack}`;
        for (const { call } of site.calls) if (call) message += `\n${at(call)}: note: called from here`;
      } else {
        message += '\nShader source has changed since compilation. Run shaders/build.sh again.';
      }
    }
  }
  throw Error(message);
}

function metalStage(stage, expected, inputs, kind) {
  const { source, frames, sites, origins, ...shape } = stage;
  assert.deepEqual(shape, expected);
  validateSourceMap(stage, inputs, 'Metal');
  assert.ok(origins.length && sites.length, 'Empty Metal source map');
  assert.ok(source.includes(`[[host_name("${shape.entry}")]] ${kind} `), 'Missing Metal entry');
  const bindings = shape.push_bytes ? ['buffer(0)'] : [];
  for (const [slot, access] of shape.uses) {
    if (access === 'read') bindings.push(`buffer(${slot + 1})`);
    if (access === 'sample') bindings.push(`texture(${slot})`);
    if (access === 'sampler') bindings.push(`sampler(${slot})`);
  }
  const bound = Array.from(source.matchAll(/\[\[((?:texture|sampler|buffer|id)\(\d+\))\]\]/g), m => m[1]);
  assert.deepEqual(bound.sort(), bindings.sort(), 'Metal binding mismatch');
  return source;
}

const buffers = ['instances', 'outlines', 'images'].map(name => [name, 'ReadBuffer']);
const fields = [...buffers, ...floats('width', 'height', 'scale')];
function scenePair(name, metal) {
  const opaque = name === 'opaque';
  const fast = name === 'ui';
  // Ports in the GPU product are sorted by name, including the numeric suffix.
  const locations = opaque ? [1] : [1, 10, 2, 3, 4, 5, 6, 7, 8, 9];
  const flat = direction => locations.map(location => [1, 5, 7, 8].includes(location)
    ? [direction, 'flat' + location, 'f32', 4] : [direction, 'flat' + location, 'u32', 1]);
  const vertex = {
    entry: metal ? (opaque ? 'vs_opaque' : 'vs_scene') : (opaque ? 'vs_op' : 'vs_ui'),
    fields: [...fields, ['reverse_base', 'u32']],
    ports: [['in', 'instance', 'u32', 1], ['in', 'vertex', 'u32', 1], ...flat('out'),
      ['out', 'position', 'f32', 4], ['out', 'smooth0', 'f32', 2]],
    uses: [[0, 'read']],
    push_bytes: 28,
  };
  const fragment = {
    entry: metal || fast || name === 'paint' ? 'fs_' + name : opaque ? 'fs_op' : 'fs_vk',
    fields: opaque ? [] : fields,
    ports: [...flat('in'), ...(opaque ? [] : [['in', 'position', 'f32', 4]]),
      ['in', 'smooth0', 'f32', 2], ['out', 'color', 'f32', 4]],
    uses: opaque ? [] : fast ? [[0, 'read'], [1, 'read']] : [[0, 'read'], [1, 'read'], [2, 'read']],
    push_bytes: opaque ? 0 : 24,
  };
  if (name === 'frames') {
    const planes = prefix => Array.from({ length: 8 }, (_, i) => [prefix + i, 'Texture']);
    fragment.fields = [...vertex.fields, ['posters', 'ReadBuffer'], ['taps', 'Sampler'],
      ...planes('color'), ...planes('chroma')];
    fragment.uses.push([7, 'read'], [8, 'sampler']);
    for (let i = 9; i <= 24; i++) fragment.uses.push([i, 'sample']);
    fragment.uses.sort();
    fragment.push_bytes = 100;
  }
  return [vertex, fragment];
}

export async function check(name, product, pair) {
  const metal = product === 'metal';
  const shared = product === 'web' || (metal && name === 'post');
  const plan = JSON.parse(member((shared ? name : name + '_' + product) + '.gpu.json'));
  assert.equal(plan.stage, 'graphics');
  assert.equal(plan.product, shared ? 'web' : product);
  assert.equal(pair.product, product);
  assert.equal(plan.entry, pair.vertex.entry);
  assert.equal(plan.fragment, pair.fragment.entry);
  assert.match(pair.edition, /^[a-f0-9]{64}$/);
  const files = [];
  assert.deepEqual(pair.inputs, plan.sources.map(source => {
    const [path, module] = Array.isArray(source) ? source : [source, 'scene'];
    const data = member(path);
    files.push(data);
    return [path, module, digest(data)];
  }), 'Stale ' + name + ' shaders. Run shaders/build.sh');
  if (product === 'web') {
    const layout = await validatePair(pair);
    checkSpans(pair, files);
    return layout;
  }
  const [vertex, fragment] = name === 'post' ? postPair(metal) : scenePair(name, metal);
  const wire = [product, JSON.stringify(vertex), JSON.stringify(fragment)].join('\n');
  assert.equal(pair.interface, digest(wire));
  const validate = metal ? metalStage : vulkanStage;
  const vs = validate(pair.vertex, vertex, pair.inputs, 'vertex');
  const fs = validate(pair.fragment, fragment, pair.inputs, 'fragment');
  checkSpans(pair, files);
  if (!metal) {
    validateSpirv(pair.vertex, vs, pair.inputs);
    validateSpirv(pair.fragment, fs, pair.inputs);
  }
  console.log(product, vertex.entry, digest(vs), fragment.entry, digest(fs));
  return digest(vs);
}

export { checkSpans, digest, member, postPair, scenePair };

// Linux and Android bind the same eight modules. Verify the complete set
// before either native consumer can replace its current shaders.
export async function vulkanModules(folder = new URL('./', import.meta.url)) {
  const modules = new Map();
  const inputs = [];
  for (const name of ['scene', 'opaque', 'ui', 'paint', 'post']) {
    const pair = JSON.parse(readFileSync(new URL(name + '.vulkan.json', folder)));
    await check(name, 'vulkan', pair);
    inputs.push(...pair.inputs);
    const prefix = name === 'scene' ? 'uber' : name;
    const vertex = Buffer.from(pair.vertex.spirv, 'base64');
    if (name === 'ui' || name === 'paint') {
      assert.ok(vertex.equals(modules.get('uber_vert')), 'Mismatched ' + name + ' vertex program');
    } else {
      modules.set(prefix + '_vert', vertex);
    }
    modules.set(prefix + '_frag', Buffer.from(pair.fragment.spirv, 'base64'));
  }
  assert.ok(current(inputs), 'Shader inputs changed during Vulkan validation. Run shaders/build.sh again.');
  return modules;
}

if (import.meta.url === pathToFileURL(process.argv[1]).href) {
  const staging = process.argv[2] && pathToFileURL(process.argv[2] + '/');
  await vulkanModules(staging);
  for (const product of ['web', 'metal']) {
    const web = product === 'web';
    const folder = staging || new URL(web ? '../ui_host_web/web/shaders/' : './', import.meta.url);
    const verify = name => check(name, product, JSON.parse(readFileSync(
      new URL(name + (web ? '' : '.' + product) + '.json', folder))));
    const scene = await verify('scene');
    await verify('post');
    await verify('opaque');
    if (!web) assert.equal(await verify('frames'), scene, 'Mismatched scene vertex program');
  }
}
