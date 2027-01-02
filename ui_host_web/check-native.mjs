import assert from 'node:assert/strict';
import { execFileSync } from 'node:child_process';
import { createHash } from 'node:crypto';
import { copyFile, cp, mkdir, mkdtemp, readFile, rm, writeFile } from 'node:fs/promises';
import { join, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';
import { fixtures, height, opaque, width } from './scene-cases.mjs';
import { cases, reference, scene } from './post-cases.mjs';

const root = fileURLToPath(new URL('.', import.meta.url));
const gfx = resolve(process.env.GFX_ROOT ?? join(root, '..', 'gfx'));
const hirsel = process.env.HIRSEL ?? 'hirsel';
const law = 'local/ui_headless_law@0/native/scene_and_post';
const passes = ['opaque', 'scene', 'post'];

function panel(fixture) {
  if (fixture.records) return fixture;
  const { words, scale } = scene(fixture);
  const records = Array.from({ length: words.length / 32 }, (_, i) => words.slice(i * 32, (i + 1) * 32));
  return {
    name: fixture.name, records, scale, tolerance: 2,
    expected(x, y) {
      const tile = (y >> 2) * (width >> 2) + (x >> 2);
      const id = fixture.rect ? tile : records.length - 2;
      return [...reference(x, y, fixture), 255, opaque(id, records.length)];
    },
  };
}

function encode({ records, scale = 1, tolerance = 0, images = [], outlines = [], drawRange = [0, 0], expected }) {
  assert(records.length && records.every(row => row.length === 32));
  const words = [scale, tolerance, records.length, outlines.length, images.length, ...drawRange,
    ...records.flat(), ...outlines, ...images];
  const bytes = Buffer.alloc(words.length * 4 + width * height * 12);
  for (const [i, word] of words.entries()) bytes.writeUInt32LE(word, i * 4);
  let at = words.length * 4;
  for (let y = 0; y < height; y++) for (let x = 0; x < width; x++) {
    const [r, g, b, a, z] = expected(x, y);
    const [lo, hi] = Array.isArray(z) ? z : [z, z];
    bytes.set([r, g, b, a], at);
    bytes.writeFloatLE(lo, at + 4);
    bytes.writeFloatLE(hi, at + 8);
    at += 12;
  }
  return bytes;
}

// Both backends read the same committed plan and helper files. Hirsel writes
// inside the member, even when the caller exports fixtures to another volume.
function build(pkg, pass) {
  execFileSync(hirsel, ['build', '.', '--gpu', pass + '.gpu.json', '--emit', 'native',
    '-o', join(pkg, pass + '_gpu.hirsel')], { cwd: root, stdio: 'inherit' });
}

async function prepare(dir) {
  const pkg = join(dir, 'consumer'), data = join(dir, 'cases');
  await mkdir(pkg);
  await mkdir(data);
  await copyFile(join(root, 'native/fixture.hdata'), join(pkg, 'hirsel.hdata'));
  for (const file of ['test.hirsel', 'render.hirsel']) await copyFile(join(root, 'native', file), join(pkg, file));
  for (const pass of passes) build(pkg, pass);
  execFileSync(hirsel, ['pack', '.', '--frozen', '-o', join(pkg, 'gfx.hpkg')], {
    cwd: gfx, stdio: 'inherit',
  });
  execFileSync(hirsel, ['add', './gfx.hpkg', '--as', 'gpu', '--allow', 'Foreign', '--offline'], {
    cwd: pkg, stdio: 'inherit',
  });
  const tests = [...fixtures, ...cases.map(panel)];
  assert.equal(width, 64);
  assert.equal(height, 48);
  const count = Buffer.alloc(4);
  count.writeUInt32LE(tests.length);
  await writeFile(join(data, 'count'), count);
  for (const [i, test] of tests.entries()) {
    await writeFile(join(data, String(i)), encode(test));
  }
  return { pkg, data, tests };
}

const target = join(root, 'target');
await mkdir(target, { recursive: true });
if (process.argv[2] === '--emit-native') {
  const dir = resolve(process.argv[3]);
  await mkdir(dir);
  const stage = await mkdtemp(join(target, 'emit-native-'));
  try {
    const { tests } = await prepare(stage);
    await cp(stage, dir, { recursive: true, force: false, errorOnExist: true });
    await writeFile(join(dir, 'names.json'), JSON.stringify(tests.map(t => t.name)));
  } finally {
    await rm(stage, { recursive: true, force: true });
  }
  process.exit(0);
}

const dir = await mkdtemp(join(target, 'check-native-'));
try {
  const { pkg, data, tests } = await prepare(dir);
  const driver = process.env.VK_DRIVER_FILES;
  execFileSync(hirsel, ['test', '.', '--frozen', '--exact', law, '--test-outputs', '.hirsel/receipts',
    '--grant', 'Foreign=hirsel.ai/gfx@1/gfx/Gfx', '--grant', 'Stdout', '--grant', 'Fs',
    '--fixture', 'cases=' + data, ...(driver ? ['--vulkan-icd', driver] : [])],
  { cwd: pkg, stdio: 'inherit' });
  const receipt = await readFile(join(pkg, '.hirsel/receipts', law + '.stdout'), 'utf8');
  const stages = new Set(passes.flatMap(pass => [pass + '.vert', pass + '.frag']));
  let next = 0;
  for (const line of receipt.trim().split('\n')) {
    if (line.startsWith('spirv ')) {
      const [, stage, encoded] = line.split(' ');
      assert(stages.delete(stage), 'Unexpected module ' + stage);
      const bytes = Buffer.from(encoded, 'base64');
      execFileSync('spirv-val', ['--target-env', 'vulkan1.3', '-'], { input: bytes });
      console.log(stage, 'Vulkan 1.3', createHash('sha256').update(bytes).digest('hex'));
    } else if (line.startsWith('case ')) {
      assert.equal(Number(line.split(' ')[1]), next);
      console.log(line, tests[next++].name);
    } else console.log(line);
  }
  assert.equal(stages.size, 0);
  assert.equal(next, tests.length);
  console.log(next, 'cases,', next * width * height, 'RGBA8 and D32 pixel pairs');
} finally {
  await rm(dir, { recursive: true, force: true });
}
