import assert from 'node:assert/strict';
import { execFileSync, spawnSync } from 'node:child_process';
import { mkdirSync, mkdtempSync, readFileSync, renameSync, rmSync, writeFileSync } from 'node:fs';
import { dirname, join, resolve } from 'node:path';
import { fileURLToPath, pathToFileURL } from 'node:url';
import { shaderByteLocation, validateSourceMap } from '../ui_host_web/web/shader.js';
import { checkSpans, digest, member, postPair, scenePair } from './check.mjs';

const dxc = () => process.env.DXC || 'dxc';
const plans = {
  scene: 'scene_metal.gpu.json', ui: 'ui_d3d12.gpu.json', paint: 'paint_d3d12.gpu.json',
  opaque: 'opaque_metal.gpu.json', post: 'post.gpu.json',
};

function shape(stage, expected, vertex, inputs) {
  const { source, frames, sites, origins, d3d12, ...actual } = stage;
  assert.deepEqual(actual, expected);
  assert.ok(typeof source === 'string' && source.length, 'Missing HLSL source');
  validateSourceMap(stage, inputs, 'HLSL');
  assert.ok(origins.length && sites.length, 'Empty HLSL source map');
  const { profile, space, constants, draw, resources } = d3d12;
  assert.equal(profile, vertex ? 'vs_6_0' : 'ps_6_0');
  assert.equal(space, vertex ? 0 : 1);
  const slot = n => Number.isInteger(n) && n >= 0 && n < 0xffffffff;
  // A trailing unused scalar can extend the host fields past the last
  // live word. Cross-check the exact size against DXIL after compilation.
  const block = value => Array.isArray(value) && value.length === 2 && slot(value[0]) && slot(value[1]);
  assert.ok(constants === null || (block(constants) && constants[1] > 0 &&
    constants[1] * 4 <= actual.push_bytes), 'Wrong D3D12 root constant block for ' + stage.entry);
  assert.ok(vertex ? block(draw) && draw[1] === 2 : draw === null,
    'Wrong D3D12 root draw block for ' + stage.entry);
  assert.ok(Array.isArray(resources));
  assert.deepEqual(resources.map(([i, kind]) => [i, kind]),
    actual.uses.map(([i, use]) => [i, use === 'sampler' ? 's' : 't']), 'Wrong D3D12 resource fields');
  for (const row of resources) assert.ok(row.length === 3 && slot(row[2]), 'Invalid D3D12 register');
  const reflection = { profile, space, constants, draw, resources };
  assert.deepEqual(d3d12, reflection);
  return { ...expected, d3d12: reflection };
}

function validate(name, pair) {
  const plan = JSON.parse(member(plans[name]));
  assert.equal(plan.stage, 'graphics');
  assert.equal(pair.product, 'd3d12');
  assert.equal(plan.entry, pair.vertex.entry);
  assert.equal(plan.fragment, pair.fragment.entry);
  assert.match(pair.edition, /^[a-f0-9]{64}$/);
  const files = [];
  assert.deepEqual(pair.inputs, plan.sources.map(source => {
    const [path, module] = Array.isArray(source) ? source : [source, 'scene'];
    const file = member(path);
    files.push(file);
    return [path, module, digest(file)];
  }), 'Stale D3D12 inputs for ' + name);
  const [vs, ps] = name === 'post' ? postPair(true) : scenePair(name, true);
  const vertex = shape(pair.vertex, vs, true, pair.inputs);
  const fragment = shape(pair.fragment, ps, false, pair.inputs);
  const wire = ['d3d12', JSON.stringify(vertex), JSON.stringify(fragment)].join('\n');
  assert.equal(pair.interface, digest(wire), 'D3D12 interface digest mismatch for ' + name);
  checkSpans(pair, files);
}

function current(inputs) {
  return inputs.every(([path, , hash]) => {
    try { return digest(member(path)) === hash; } catch { return false; }
  });
}

function diagnostics(log, file, stage, inputs) {
  if (!current(inputs)) return log + '\nShader source has changed since compilation. Rebuild the D3D12 products.';
  const source = Buffer.from(stage.source);
  const lines = [0];
  for (let i = 0; i < source.length; i++) if (source[i] === 10) lines.push(i + 1);
  const at = p => 'ui_host_web/' + p.path + ':' + p.line + ':' + p.column;
  const notes = [];
  for (const [, path, line, col] of log.matchAll(/^(.+):([1-9]\d*):([1-9]\d*): (?:fatal )?error:/gm)) {
    if (resolve(path) !== file) continue;
    const byte = lines[line - 1] + Number(col) - 1;
    if (byte >= (lines[line] ?? source.length)) continue;
    const site = shaderByteLocation(stage, inputs, byte, byte + 1);
    if (!site) continue;
    const what = site.generated ? 'generated operation' : 'expression';
    notes.push(at(site) + ': note: ' + what + ' in ' + site.calls[0].stack);
    for (const { call } of site.calls) if (call) notes.push(at(call) + ': note: called from here');
  }
  return [log, ...notes].join('\n');
}

function compile(dir, stage, inputs) {
  const { entry, d3d12: { profile, space, constants, draw, resources } } = stage;
  const file = join(dir, entry + '.hlsl'), output = join(dir, entry + '.dxil');
  const listing = join(dir, entry + '.asm');
  writeFileSync(file, stage.source);
  const r = spawnSync(dxc(), ['-HV', '2021', '-Ges', '-Gis', '-WX', '-pack-prefix-stable',
    '-fdiagnostics-format=clang', '-T', profile, '-E', entry, '-Fo', output, '-Fc', listing, file],
    { encoding: 'utf8', maxBuffer: 8 << 20 });
  if (r.error) throw r.error;
  if (r.status !== 0) throw Error('DXC failed for ' + entry + ' (' + (r.signal ?? r.status) + ')\n' +
    diagnostics(r.stderr + r.stdout, file, stage, inputs));
  if (r.stderr) process.stderr.write(r.stderr);
  const bytecode = readFileSync(output);
  assert.ok(bytecode.length >= 32 && bytecode.toString('ascii', 0, 4) === 'DXBC' &&
    bytecode.readUInt32LE(24) === bytecode.length, 'Incomplete DXIL container for ' + entry);
  const asm = readFileSync(listing, 'utf8');
  const expected = resources.map(([i, kind, reg]) => ['hRes' + i, kind + reg, space]);
  if (constants) expected.push(['HData', 'cb' + constants[0], space]);
  if (draw) expected.push(['HDraw', 'cb' + draw[0], space]);
  const bindings = Array.from(asm.matchAll(/^; (\w+) .*[ \t]((?:cb|[tsu])\d+)(?:,space(\d+))?[ \t]+1[ \t]*\r?$/gm),
    ([, name, register, unit]) => [name, register, Number(unit ?? 0)]);
  assert.deepEqual(bindings.sort(), expected.sort(), 'DXIL register mismatch for ' + entry);
  const sizes = new Map(Array.from(asm.matchAll(/^;\s*}\s+(HData|HDraw);\s*;\s*Offset:\s*0\s+Size:\s*(\d+)/gm),
    ([, key, size]) => [key, Number(size)]));
  for (const [key, value] of [['HData', constants], ['HDraw', draw]]) {
    if (value) assert.equal(sizes.get(key), 4 * value[1], 'DXIL block size mismatch for ' + entry);
  }
  for (const [, index, offset] of asm.matchAll(/^;\s+uint hWord(\d+);\s*;\s*Offset:\s*(\d+)/gm)) {
    assert.equal(Number(offset), 4 * Number(index), 'DXIL word offset mismatch for ' + entry);
  }
  return bytecode;
}

// Parameter indices are local to the stage. Vertex comes first. The pixel
// stage starts at the vertex parameter count. Each resource gets its own
// one-descriptor table, so textures and samplers can use different heaps.
function roots(stage, vertex) {
  const { space, constants, draw, resources } = stage.d3d12;
  const visibility = vertex ? 'SHADER_VISIBILITY_VERTEX' : 'SHADER_VISIBILITY_PIXEL';
  const entries = [];
  let cost = 0;
  function block(value) {
    if (!value) return '{0, 0, 0}';
    const [slot, words] = value, id = entries.length;
    cost += words;
    entries.push('RootConstants(num32BitConstants=' + words + ', b' + slot +
      ', space=' + space + ', visibility=' + visibility + ')');
    return '{' + [slot, words, id].join(', ') + '}';
  }
  const data = block(constants), base = block(draw), fields = new Map();
  for (const [word, kind, slot] of resources) {
    fields.set(word, { kind, slot, id: entries.length });
    const range = kind === 's' ? 'Sampler' : 'SRV';
    entries.push('DescriptorTable(' + range + '(' + kind + slot + ', space=' +
      space + '), visibility=' + visibility + ')');
    cost++;
  }
  return { entries, data, base, fields, cost };
}

function rootSignature(dir, name, pair, stages) {
  const vs = stages.get(pair.vertex.entry).layout, ps = stages.get(pair.fragment.entry).layout;
  assert.ok(vs.cost + ps.cost <= 64, 'D3D12 root signature too large for ' + name);
  const source = join(dir, name + '.root.hlsl'), file = join(dir, name + '.rs');
  writeFileSync(source, '#define ROOT "' + [...vs.entries, ...ps.entries].join(', ') + '"\n');
  execFileSync(dxc(), ['-T', 'rootsig_1_0', '-E', 'ROOT', '-Fo', file, source]);
  for (const stage of [pair.vertex, pair.fragment]) {
    execFileSync(dxc(), ['-dumpbin', '-verifyrootsignature', file, join(dir, stage.entry + '.dxil')]);
  }
  return readFileSync(file);
}

function header(dir, stages, pairs) {
  const rows = [
    '#pragma once', '#include <stddef.h>', '#include <stdint.h>', '',
    'typedef struct { const char *name, *type; char kind; uint32_t slot, parameter; } HirselUiD3D12Field;',
    'typedef struct { uint32_t slot, words, parameter; } HirselUiD3D12Block;',
    'typedef struct {',
    '    const unsigned char *dxil;',
    '    size_t size;',
    '    uint32_t space, field_count, parameter_count;',
    '    HirselUiD3D12Block constants, draw;',
    '    const HirselUiD3D12Field *fields;',
    '} HirselUiD3D12Stage;',
    'typedef struct {',
    '    const HirselUiD3D12Stage *vertex, *fragment;',
    '    const unsigned char *root;',
    '    size_t root_size;',
    '} HirselUiD3D12Program;', '',
  ];
  function binary(name, bytecode) {
    rows.push('static const unsigned char ' + name + '[] = {');
    for (let i = 0; i < bytecode.length; i += 24)
      rows.push('    ' + bytecode.subarray(i, i + 24).join(',') + ',');
    rows.push('};');
  }
  for (const [entry, { stage, bytecode, layout }] of stages) {
    const symbol = 'hirsel_ui_d3d12_' + entry;
    binary(symbol + '_dxil', bytecode);
    if (stage.fields.length) {
      rows.push('static const HirselUiD3D12Field ' + symbol + '_fields[] = {');
      for (const [i, [name, type]] of stage.fields.entries()) {
        const binding = layout.fields.get(i);
        const register = binding ? "'" + binding.kind + "', " + binding.slot + ', ' + binding.id : '0, 0, 0';
        rows.push('    {"' + name + '", "' + type + '", ' + register + '},');
      }
      rows.push('};');
    }
    rows.push('static const HirselUiD3D12Stage ' + symbol + ' = {',
      '    ' + symbol + '_dxil, sizeof(' + symbol + '_dxil), ' +
      [stage.d3d12.space, stage.fields.length, layout.entries.length].join(', ') + ',',
      '    ' + layout.data + ', ' + layout.base + ', ' + (stage.fields.length ? symbol + '_fields' : 'NULL'),
      '};', '');
  }
  for (const [name, pair] of pairs) {
    const symbol = 'hirsel_ui_d3d12_' + name + '_root';
    binary(symbol, rootSignature(dir, name, pair, stages));
    rows.push('static const HirselUiD3D12Program hirsel_ui_d3d12_' + name + ' = {',
      '    &hirsel_ui_d3d12_' + pair.vertex.entry + ', &hirsel_ui_d3d12_' + pair.fragment.entry + ',',
      '    ' + symbol + ', sizeof(' + symbol + ')};');
  }
  return rows.join('\n') + '\n';
}

export function link(from) {
  const root = fileURLToPath(new URL('../', import.meta.url));
  const target = join(root, 'ui_host_web', 'target');
  if (!from) mkdirSync(target, { recursive: true });
  const dir = from || mkdtempSync(join(target, 'd3d12-'));
  try {
    const pairs = new Map();
    for (const [name, plan] of Object.entries(plans)) {
      const file = join(dir, name + '.d3d12.json');
      if (!from) {
        const r = spawnSync(process.env.HIRSEL || 'hirsel',
          ['build', 'ui_host_web', '--gpu', plan, '--emit', 'd3d12', '-o', file], { cwd: root, stdio: 'inherit' });
        if (r.error) throw r.error;
        if (r.status !== 0) throw Error('Hirsel failed for ' + plan + ' (' + (r.signal ?? r.status) + ')');
      }
      pairs.set(name, JSON.parse(readFileSync(file)));
    }
    return pairs;
  } finally {
    if (!from) rmSync(dir, { recursive: true, force: true });
  }
}

export function build(output, from) {
  const parent = dirname(resolve(output));
  mkdirSync(parent, { recursive: true });
  const dir = mkdtempSync(join(parent, '.d3d12-'));
  try {
    const pairs = link(from), stages = new Map();
    for (const [name, pair] of pairs) {
      validate(name, pair);
      for (const stage of [pair.vertex, pair.fragment]) {
        const previous = stages.get(stage.entry);
        if (previous) {
          assert.ok(previous.stage.source === stage.source, 'Conflicting HLSL for ' + stage.entry);
          assert.deepEqual(previous.stage.d3d12, stage.d3d12);
        } else {
          stages.set(stage.entry, { stage, inputs: pair.inputs, layout: roots(stage, stage === pair.vertex) });
        }
      }
    }
    const version = execFileSync(dxc(), ['--version'], { encoding: 'utf8' });
    assert.match(version, /\b1\.10\.2611\.19\b/, 'Expected Microsoft DXC v1.10.2611');
    for (const item of stages.values()) item.bytecode = compile(dir, item.stage, item.inputs);
    const file = join(dir, 'ui_d3d12.h');
    writeFileSync(file, header(dir, stages, pairs));
    for (const [name, pair] of pairs) assert.ok(current(pair.inputs), 'Stale shader inputs for ' + name);
    renameSync(file, output);
    return stages.size;
  } finally {
    rmSync(dir, { recursive: true, force: true });
  }
}

if (import.meta.url === pathToFileURL(process.argv[1]).href) {
  const [output, option, from] = process.argv.slice(2);
  if (!output || (process.argv.length !== 3 && !(process.argv.length === 5 && option === '--from' && from))) {
    console.error('usage: node shaders/d3d12.mjs OUTPUT.h [--from PRODUCTS]');
    process.exitCode = 2;
  } else {
    try {
      console.log(build(output, from), 'DXIL stages in', output);
    } catch (error) {
      console.error(error.message);
      process.exitCode = 1;
    }
  }
}
