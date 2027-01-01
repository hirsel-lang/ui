import { execFileSync } from 'node:child_process';
import { readFileSync, writeFileSync } from 'node:fs';
import { POST_FIELDS } from './web/renderer_webgpu.js';

const root = new URL('.', import.meta.url);
const target = new URL('web/shaders/post.wgsl', root);
function compile(...args) {
  return execFileSync(process.env.HIRSEL_GPU || 'hirsel-gpu', [...args, 'web/shaders/post.hirsel'],
    { cwd: root, encoding: 'utf8' });
}

const bindings = compile('bindings', 'graphics', 'vs_main', 'fs_main');
const types = { src: 'Texture_fs_main', taps: 'Sampler_fs_main', mode: 'u32', radius: 'u32', clip_flags: 'u32' };
const fields = POST_FIELDS.map(name => `    ${name}: ${types[name] ?? 'f32'},`).join('\n');
if (!bindings.includes(`pub type Args_fs_main: plain {\n${fields}\n}`) ||
    !bindings.includes('pub fn push_bytes_vs_main() -> u32 noalloc { 0u32 }')) {
  throw Error('post.hirsel parameters disagree with the WebGPU host layout');
}

const code = '// Generated from web/shaders/post.hirsel by node build-post.mjs\n' +
  compile('wgsl', 'vertex', 'vs_main') + compile('wgsl', 'fragment', 'fs_main').trimEnd() + '\n';
if (process.argv.includes('--check')) {
  if (readFileSync(target, 'utf8') !== code) throw Error('Regenerate web/shaders/post.wgsl');
} else {
  writeFileSync(target, code);
}
