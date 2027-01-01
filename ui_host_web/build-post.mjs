import { execFileSync } from 'node:child_process';
import { mkdirSync, mkdtempSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { deepStrictEqual } from 'node:assert';
import { dirname, join, relative } from 'node:path';
import { fileURLToPath } from 'node:url';
import { parseArgs } from 'node:util';
import { POST_FIELDS } from './web/renderer_webgpu.js';

const root = dirname(fileURLToPath(import.meta.url));
const target = join(root, 'web/shaders/post.wgsl');
const { values } = parseArgs({ options: {
  check: { type: 'boolean' }, release: { type: 'boolean' }, remote: { type: 'boolean' },
} });

function buildPair() {
  const args = ['build', '.', '--gpu', 'post.gpu.json'];
  if (values.release) args.push('--release');
  if (values.remote) args.push('--remote');
  mkdirSync(join(root, 'target'), { recursive: true });
  const scratch = mkdtempSync(join(root, 'target', 'web-post-'));
  try {
    const output = join(scratch, 'pair.json');
    execFileSync(process.env.HIRSEL || 'hirsel', [...args, '-o', relative(root, output)],
      { cwd: root, stdio: 'inherit' });
    return JSON.parse(readFileSync(output, 'utf8'));
  } finally {
    rmSync(scratch, { recursive: true, force: true });
  }
}

const { vertex, fragment } = buildPair();
const types = { src: 'Texture', taps: 'Sampler', mode: 'u32', radius: 'u32', clip_flags: 'u32' };
deepStrictEqual([vertex.entry, fragment.entry], ['vs_main', 'fs_main']);
deepStrictEqual(vertex.fields, [], 'post vertex stage must have no resources or push parameters');
deepStrictEqual(fragment.fields, POST_FIELDS.map(name => [name, types[name] ?? 'f32']),
  'post.hirsel parameters disagree with the WebGPU host layout');

const code = '// Generated from web/shaders/post.hirsel by node build-post.mjs\n' +
  vertex.source + '\n' + fragment.source.trimEnd() + '\n';
if (values.check) {
  if (readFileSync(target, 'utf8') !== code) throw Error('Regenerate web/shaders/post.wgsl');
} else {
  writeFileSync(target, code);
}
