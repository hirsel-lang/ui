import { execFileSync } from 'node:child_process';
import { readFileSync, writeFileSync } from 'node:fs';
import { deepStrictEqual } from 'node:assert';
import { POST_FIELDS } from './web/renderer_webgpu.js';

const root = new URL('.', import.meta.url);
const target = new URL('web/shaders/post.wgsl', root);
const { vertex, fragment } = JSON.parse(execFileSync(process.env.HIRSEL_GPU || 'hirsel-gpu',
  ['web', 'graphics', 'vs_main', 'fs_main', 'web/shaders/post.hirsel'], { cwd: root, encoding: 'utf8' }));

const types = { src: 'Texture', taps: 'Sampler', mode: 'u32', radius: 'u32', clip_flags: 'u32' };
deepStrictEqual([vertex.entry, fragment.entry], ['vs_main', 'fs_main']);
deepStrictEqual(vertex.fields, [], 'post vertex stage must have no resources or push parameters');
deepStrictEqual(fragment.fields, POST_FIELDS.map(name => [name, types[name] ?? 'f32']),
  'post.hirsel parameters disagree with the WebGPU host layout');

const code = '// Generated from web/shaders/post.hirsel by node build-post.mjs\n' +
  vertex.source + '\n' + fragment.source.trimEnd() + '\n';
if (process.argv.includes('--check')) {
  if (readFileSync(target, 'utf8') !== code) throw Error('Regenerate web/shaders/post.wgsl');
} else {
  writeFileSync(target, code);
}
