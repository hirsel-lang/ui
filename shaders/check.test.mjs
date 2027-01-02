import assert from 'node:assert/strict';
import { spawnSync } from 'node:child_process';
import { cpSync, mkdirSync, mkdtempSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { test } from 'node:test';
import { fileURLToPath, pathToFileURL } from 'node:url';
import { check } from './check.mjs';
import { embed } from './vulkan.mjs';

const read = file => JSON.parse(readFileSync(new URL(file, import.meta.url)));

test('all packaged maps refer to actual UTF-8 input spans, declarations and caller coordinates', async () => {
  for (const [product, names] of [['web', ['scene', 'opaque', 'post']], ['metal', ['opaque', 'frames', 'scene', 'post']],
    ['vulkan', ['opaque', 'ui', 'paint', 'scene', 'post']]]) {
    for (const name of names) {
      const file = product === 'web' ? '../ui_host_web/web/shaders/' + name + '.json' : name + '.' + product + '.json';
      const pair = read(file);
      await check(name, product, pair);
      for (const stage of [pair.vertex, pair.fragment]) {
        if (product === 'vulkan') continue;
        const bytes = Buffer.from(stage.source);
        const decoder = new TextDecoder('utf-8', { fatal: true });
        for (const [start, end] of stage.origins) decoder.decode(bytes.subarray(start, end));
      }
    }
    for (const [change, reason] of [
      [fs => { fs.sites[0][3] = 10000000; }, /source span/],
      [fs => { fs.frames[1][3][3]++; }, /source span/],
      [fs => { fs.sites.at(-1)[5]++; }, /source column/],
      [fs => { fs.frames[1][2] = fs.frames[0][2]; }, /declaration/],
      [fs => { fs.frames[1][0] = 'wrong -> ' + fs.frames[1][0]; }, /caller/],
      [fs => { fs.frames.find(([, parent]) => parent > 0)[1] = 0; }, /caller/],
    ]) {
      const pair = read(product === 'web' ? '../ui_host_web/web/shaders/post.json' : 'post.' + product + '.json');
      change(pair.fragment);
      await assert.rejects(check('post', product, pair), reason);
    }
  }
});

test('spirv-val identifies the failing inlined expression and leaves module setup unmapped', async () => {
  const pair = read('post.vulkan.json');
  const fs = pair.fragment;
  const bytes = Buffer.from(fs.spirv, 'base64');
  // Change OpFMul to OpIMul at the second rounded_box call. Both instructions
  // have the same size, so the validator and the source map see the same offsets.
  const [offset, , index] = fs.origins.find(([at, , site]) =>
    bytes.readUInt16LE(at) === 133 &&
    fs.frames[fs.sites[site][0]][0].endsWith('geometry.clip_coverage -> geometry.rounded_box'));
  const [, , , , line, col, generated] = fs.sites[index];
  assert.equal(generated, false);
  let ordinal = 1;
  for (let at = 20; at < offset; at += 4 * bytes.readUInt16LE(at + 2)) ordinal++;
  bytes.writeUInt16LE(132, offset);
  fs.spirv = bytes.toString('base64');
  await assert.rejects(check('post', 'vulkan', pair), error => {
    assert.ok(error.message.includes(`error: line ${ordinal}:`));
    assert.match(error.message, /OpIMul/);
    assert.ok(error.message.includes(`geometry.hirsel:${line}:${col}: note: expression in fs_vk`));
    assert.equal(error.message.match(/note: called from/g).length, 4);
    return true;
  });
  bytes.writeUInt16LE(133, offset);
  // Physical32 requires a capability absent from this module.
  let memory;
  for (let at = 20; at < bytes.length; at += 4 * bytes.readUInt16LE(at + 2)) {
    if (bytes.readUInt16LE(at) === 14) { memory = at; break; }
  }
  assert.ok(memory);
  bytes.writeUInt32LE(1, memory + 4);
  fs.spirv = bytes.toString('base64');
  await assert.rejects(check('post', 'vulkan', pair), error => {
    assert.match(error.message, /OpMemoryModel/);
    assert.doesNotMatch(error.message, /: note:/);
    return true;
  });
});

test('Vulkan maps exclude the header, operands, partial words and incomplete instructions', async () => {
  for (const [change, reason] of [
    [fs => { fs.origins[0][0] = 0; }, /source range/],
    [fs => { fs.origins[0][0] += 4; }, /source range/],
    [fs => { fs.origins[0][1] = fs.origins.splice(1, 1)[0][1]; }, /one instruction/],
    [fs => { fs.origins.at(-1)[1]--; }, /source range/],
    [fs => { fs.origins.at(-1)[2] = fs.sites.length; }, /source range/],
    [fs => { fs.spirv = Buffer.from(fs.spirv, 'base64').subarray(0, -1).toString('base64'); }, /module/],
    [fs => {
      const bytes = Buffer.from(fs.spirv, 'base64');
      bytes.writeUInt32LE(0x00010600, 4);
      fs.spirv = bytes.toString('base64');
    }, /SPIR-V 1.3/],
    [fs => {
      const bytes = Buffer.from(fs.spirv, 'base64');
      bytes.writeUInt16LE(0, 22);
      fs.spirv = bytes.toString('base64');
    }, /instruction size/],
  ]) {
    const pair = read('post.vulkan.json');
    change(pair.fragment);
    await assert.rejects(check('post', 'vulkan', pair), reason);
  }
});

test('the C and Hirsel Vulkan consumers share eight checked modules and keep them on failure', async t => {
  const root = mkdtempSync(join(tmpdir(), 'ui vulkan '));
  t.after(() => rmSync(root, { recursive: true, force: true }));
  const header = join(root, 'include', 'shader_spv_embedded.h');
  const hirsel = join(root, 'shaders.hirsel');
  const folder = pathToFileURL(root + '/');
  const bytes = new Map();
  for (const name of ['scene', 'opaque', 'ui', 'paint', 'post']) {
    const file = name + '.vulkan.json';
    const pair = read(file);
    cpSync(new URL(file, import.meta.url), join(root, file));
    for (const stage of [pair.vertex, pair.fragment]) bytes.set(stage.spirv, stage.entry);
  }
  assert.equal(bytes.size, 8);
  await embed(header, hirsel, folder);
  const c = readFileSync(header, 'utf8');
  const h = readFileSync(hirsel, 'utf8');
  assert.equal(h, readFileSync(new URL('../ui_host_linux/vulkan/shaders.hirsel', import.meta.url), 'utf8'));
  const arrays = [...c.matchAll(/uint32_t k_(\w+)_spv\[\] = \{ (.*) \};/g)];
  assert.equal(arrays.length, 8);
  for (const [, name, words] of arrays) {
    const parts = words.split(', ');
    const data = Buffer.alloc(parts.length * 4);
    parts.forEach((word, i) => data.writeUInt32LE(parseInt(word, 16), i * 4));
    assert.ok(bytes.delete(data.toString('base64')), name);
    assert.ok(h.includes('const ' + name.toUpperCase() + ': FrozenBytes =\n    b"' +
      data.toString('hex').replace(/../g, '\\x$&') + '"'), name);
  }
  const last = read('post.vulkan.json');
  last.inputs[0][2] = '0'.repeat(64);
  writeFileSync(join(root, 'post.vulkan.json'), JSON.stringify(last));
  await assert.rejects(embed(header, hirsel, folder), /Stale post shaders/);
  assert.equal(readFileSync(header, 'utf8'), c);
  assert.equal(readFileSync(hirsel, 'utf8'), h);
});

test('an offline Metal error in the combined file points back to the helper and its callers', t => {
  const root = mkdtempSync(join(tmpdir(), 'ui metal '));
  t.after(() => rmSync(root, { recursive: true, force: true }));
  const products = join(root, 'shaders');
  mkdirSync(products);
  const input = join(root, 'ui_host_web');
  for (const name of ['opaque', 'scene', 'frames', 'post']) {
    const file = name + '.metal.json';
    cpSync(new URL(file, import.meta.url), join(products, file));
    for (const [path] of read(file).inputs) {
      cpSync(new URL('../ui_host_web/' + path, import.meta.url), join(input, path));
    }
  }
  const script = fileURLToPath(new URL('../ui_host_darwin/native/embed-metal.py', import.meta.url));
  const run = (...args) => spawnSync('python3', [script, products, root, ...args],
    { encoding: 'utf8', maxBuffer: 8 << 20 });
  const first = run();
  assert.equal(first.status, 0, first.stderr);
  const file = join(root, 'uber.metal');
  const data = readFileSync(file);
  const { fragment: fs } = read('post.metal.json');
  const base = data.indexOf(fs.source);
  assert.ok(base > 0);
  const row = fs.origins.find(([, , i]) => {
    const [frame, , , , , , generated] = fs.sites[i];
    return !generated && fs.frames[frame][0].endsWith('panel_coverage -> geometry.rounded_box');
  });
  const [, , , , line, col] = fs.sites[row[2]];
  const at = offset => {
    const prefix = data.subarray(0, base + offset);
    return `${file}:${prefix.toString().split('\n').length}:${prefix.length - prefix.lastIndexOf(10)}`;
  };
  const reject = (...where) => {
    const log = where.map(p => p + ': error: rejected by test SDK').join('\n');
    const result = run(process.execPath, '-e', 'console.error(process.argv[1]); process.exitCode = 17', log);
    assert.equal(result.status, 17, result.stderr);
    assert.ok(result.stderr.includes(log));
    return result.stderr;
  };
  const error = reject(at(row[0]), at(0), at(row[1]), at(row[0]).replace('uber.metal', 'other.metal'));
  assert.ok(error.includes(`geometry.hirsel:${line}:${col}: note: expression in`));
  assert.equal(error.match(/note: called from/g).length, 3);
  assert.equal(error.match(/note: expression in/g).length, 1);
  assert.match(reject(at(fs.origins[0][0])), /note: generated operation/);
  writeFileSync(join(input, 'web/shaders/geometry.hirsel'), '// edited during compilation');
  const stale = reject(at(row[0]));
  assert.match(stale, /has changed/);
  assert.doesNotMatch(stale, /: note:/);
});

test('a scene helper edit invalidates every packaged scene including the opaque passes', async () => {
  for (const [product, names] of [['web', ['scene', 'opaque']], ['metal', ['opaque', 'frames', 'scene']],
    ['vulkan', ['opaque', 'ui', 'paint', 'scene']]]) {
    for (const name of names) {
      const pair = read(product === 'web' ? '../ui_host_web/web/shaders/' + name + '.json' : name + '.' + product + '.json');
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
