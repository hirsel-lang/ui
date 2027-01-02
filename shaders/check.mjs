import assert from 'node:assert/strict';
import { execFileSync } from 'node:child_process';
import { createHash } from 'node:crypto';
import { readFileSync } from 'node:fs';
import { pathToFileURL } from 'node:url';

const digest = data => createHash('sha256').update(data).digest('hex');
const member = name => readFileSync(new URL('../ui_host_web/' + name, import.meta.url));
const postVertex = {
  entry: 'vs_vk',
  fields: [],
  ports: [['in', 'vertex', 'u32', 1], ['out', 'position', 'f32', 4], ['out', 'smooth0', 'f32', 2]],
  uses: [],
  push_bytes: 0,
};
const postFragment = {
  entry: 'fs_vk',
  fields: [
    ['src', 'Texture'], ['taps', 'Sampler'],
    ...['src_w', 'src_h', 'x', 'y', 'width', 'height', 'tl', 'tr', 'br', 'bl',
      'origin_x', 'origin_y', 'scale', 'opacity'].map(name => [name, 'f32']),
    ...['mode', 'inset', 'clip_flags', 'radius'].map(name => [name, 'u32']),
    ...['clip_l', 'clip_t', 'clip_r', 'clip_b'].map(name => [name, 'f32']),
  ],
  ports: [['in', 'position', 'f32', 4], ['in', 'smooth0', 'f32', 2], ['out', 'color', 'f32', 4]],
  uses: [[0, 'sample'], [1, 'sampler']],
  push_bytes: 96,
};

function validate({ spirv, ...shape }, expected) {
  assert.deepEqual(shape, expected);
  const bytes = Buffer.from(spirv, 'base64');
  assert.equal(bytes.toString('base64'), spirv);
  execFileSync('spirv-val', ['--target-env', 'vulkan1.3', '-'], { input: bytes });
  return bytes;
}

const buffers = ['instances', 'outlines', 'images'].map(name => [name, 'ReadBuffer']);
const fields = [...buffers, ...['width', 'height', 'scale'].map(name => [name, 'f32'])];
function scenePair(opaque, fast) {
  // Ports in the GPU product are sorted by name, including the numeric suffix.
  const locations = opaque ? [1] : [1, 10, 2, 3, 4, 5, 6, 7, 8, 9];
  const flat = direction => locations.map(location => [1, 5, 7, 8].includes(location)
    ? [direction, 'flat' + location, 'f32', 4] : [direction, 'flat' + location, 'u32', 1]);
  const vertex = {
    entry: opaque ? 'vs_op' : 'vs_ui',
    fields: [...fields, ['reverse_base', 'u32']],
    ports: [['in', 'instance', 'u32', 1], ['in', 'vertex', 'u32', 1], ...flat('out'),
      ['out', 'position', 'f32', 4], ['out', 'smooth0', 'f32', 2]],
    uses: [[0, 'read']],
    push_bytes: 28,
  };
  const fragment = {
    entry: opaque ? 'fs_op' : fast ? 'fs_ui' : 'fs_vk',
    fields: opaque ? [] : fields,
    ports: [...flat('in'), ...(opaque ? [] : [['in', 'position', 'f32', 4]]),
      ['in', 'smooth0', 'f32', 2], ['out', 'color', 'f32', 4]],
    uses: opaque ? [] : fast ? [[0, 'read'], [1, 'read']] : [[0, 'read'], [1, 'read'], [2, 'read']],
    push_bytes: opaque ? 0 : 24,
  };
  return [vertex, fragment];
}

const folder = process.argv[2] ? pathToFileURL(process.argv[2] + '/') : new URL('./', import.meta.url);

function check(name, vertex, fragment) {
  const plan = JSON.parse(member(name + '_vulkan.gpu.json'));
  const pair = JSON.parse(readFileSync(new URL(name + '.vulkan.json', folder)));
  assert.equal(plan.stage, 'graphics');
  assert.equal(plan.product, 'vulkan');
  assert.equal(plan.entry, vertex.entry);
  assert.equal(plan.fragment, fragment.entry);
  assert.equal(pair.product, plan.product);
  assert.match(pair.edition, /^[a-f0-9]{64}$/);
  assert.deepEqual(pair.inputs, plan.sources.map(source => {
    const [path, module] = Array.isArray(source) ? source : [source, 'scene'];
    return [path, module, digest(member(path))];
  }), 'Stale ' + name + ' shaders. Run shaders/build.sh');
  const wire = ['vulkan', JSON.stringify(vertex), JSON.stringify(fragment)].join('\n');
  assert.equal(pair.interface, digest(wire));
  const vs = validate(pair.vertex, vertex);
  const fs = validate(pair.fragment, fragment);
  console.log(vertex.entry, digest(vs), fragment.entry, digest(fs));
  return vs;
}

const scene = check('scene', ...scenePair(false, false));
assert.deepEqual(check('ui', ...scenePair(false, true)), scene);
check('opaque', ...scenePair(true, false));
check('post', postVertex, postFragment);
