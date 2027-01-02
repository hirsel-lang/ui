import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { test } from 'node:test';
import { check } from './check.mjs';

const read = file => JSON.parse(readFileSync(new URL(file, import.meta.url)));

test('a scene helper edit invalidates every packaged scene including the opaque passes', async () => {
  for (const [product, names] of [['web', ['scene']], ['metal', ['opaque', 'frames', 'scene']],
    ['vulkan', ['opaque', 'ui', 'paint', 'scene']]]) {
    for (const name of names) {
      const pair = read(product === 'web' ? '../ui_host_web/web/shaders/scene.json' : name + '.' + product + '.json');
      pair.inputs.find(([path]) => path === 'web/shaders/geometry.hirsel')[2] = 'f'.repeat(64);
      await assert.rejects(check(name, product, pair), /Stale/);
    }
  }
});

test('native post rejects a swapped field, wrong push width, wrong stage or wrong product', async () => {
  for (const product of ['metal', 'vulkan']) {
    const file = 'post.' + product + '.json';
    for (const change of [
      pair => { pair.product = 'web'; },
      pair => { pair.fragment.entry = pair.vertex.entry; },
      pair => { pair.fragment.push_bytes += 4; },
      pair => { pair.fragment.fields.splice(2, 2, ...pair.fragment.fields.slice(2, 4).reverse()); },
      pair => { pair.fragment.uses.reverse(); },
      pair => { pair.interface = '0'.repeat(64); },
    ]) {
      const pair = read(file);
      change(pair);
      await assert.rejects(check('post', product, pair), assert.AssertionError);
    }
  }
});

test('Metal video checks both planes, the exported functions and the nested source map', async () => {
  for (const [change, reason] of [
    [fs => { fs.source = fs.source.replace('texture(24)', 'texture(16)'); }, /binding mismatch/],
    [fs => { fs.source = fs.source.replace('buffer(8)', 'buffer(7)'); }, /binding mismatch/],
    [fs => { fs.source = fs.source.replace('sampler(8)', 'sampler(0)'); }, /binding mismatch/],
    [fs => { fs.source = fs.source.replace('host_name("fs_frames")', 'host_name("fs_sceneX")'); }, /Missing Metal entry/],
    [fs => { fs.frames[1][1] = 1; }, /call frame/],
    [fs => { fs.sites[0][1] = 99; }, /source site/],
    [fs => { fs.origins[0][1] = fs.origins[1][1]; }, /source range/],
    [fs => { fs.origins.at(-1)[1] = fs.source.length + 1; }, /source range/],
  ]) {
    const pair = read('frames.metal.json');
    change(pair.fragment);
    await assert.rejects(check('frames', 'metal', pair), reason);
  }
});
