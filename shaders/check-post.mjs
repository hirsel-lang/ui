import assert from 'node:assert/strict';
import { execFileSync } from 'node:child_process';
import { createHash } from 'node:crypto';
import { readFileSync } from 'node:fs';

const digest = data => createHash('sha256').update(data).digest('hex');
const member = name => readFileSync(new URL('../ui_host_web/' + name, import.meta.url));
const plan = JSON.parse(member('post_vulkan.gpu.json'));
const pair = JSON.parse(readFileSync(process.argv[2] ?? new URL('post.vulkan.json', import.meta.url)));
assert.equal(plan.stage, 'graphics');
assert.equal(plan.product, 'vulkan');
assert.equal(pair.product, plan.product);
assert.equal(pair.vertex.entry, plan.entry);
assert.equal(pair.fragment.entry, plan.fragment);
assert.match(pair.edition, /^[a-f0-9]{64}$/);
assert.deepEqual(pair.inputs, plan.sources.map(source => {
  const [path, name] = Array.isArray(source) ? source : [source, 'scene'];
  return [path, name, digest(member(path))];
}), 'Stale Linux post-processing shaders. Run shaders/build.sh --hirsel');

const vertex = {
  entry: 'vs_vk',
  fields: [],
  ports: [['in', 'vertex', 'u32', 1], ['out', 'position', 'f32', 4], ['out', 'smooth0', 'f32', 2]],
  uses: [],
  push_bytes: 0,
};
const fragment = {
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

assert.equal(pair.interface, digest(['vulkan', JSON.stringify(vertex), JSON.stringify(fragment)].join('\n')));
for (const stage of [vertex, fragment]) {
  const module = stage === vertex ? pair.vertex : pair.fragment;
  console.log(stage.entry, digest(validate(module, stage)));
}
