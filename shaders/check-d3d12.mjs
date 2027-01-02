import assert from 'node:assert/strict';
import { execFileSync, spawnSync } from 'node:child_process';
import { mkdirSync, mkdtempSync, readFileSync, readdirSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { test } from 'node:test';
import { build, link } from './d3d12.mjs';

function signature(listing, direction) {
  const rows = listing.split('; ' + direction + ' signature:')[1].split(/^; -+ /m)[1].split(/^;\s*$/m)[0];
  return Array.from(rows.matchAll(/^; (\w+)\s+(\d+)\s+([xyzw]+)\s+(\d+)\s+\S+\s+(\w+)/gm),
    ([, name, index, mask, reg, type]) => [name, index, mask, reg, type].join(' '));
}

test('five D3D12 UI passes', async t => {
  const root = mkdtempSync(join(tmpdir(), 'ui d3d12 '));
  t.after(() => rmSync(root, { recursive: true, force: true }));
  const products = join(root, 'products');
  const published = join(root, 'include'), output = join(published, 'ui.h');
  mkdirSync(products);
  const file = name => join(products, name + '.d3d12.json');
  const pairs = link(process.argv[2]);
  for (const [name, pair] of pairs) writeFileSync(file(name), JSON.stringify(pair));

  assert.equal(build(output, products), 8);
  const header = readFileSync(output, 'utf8');
  const dxc = process.env.DXC || 'dxc';
  function unpack(suffix, ext) {
    const pattern = new RegExp('unsigned char hirsel_ui_d3d12_(\\w+)_' + suffix + '\\[\\] = \\{([^}]*)\\}', 'g');
    const files = new Map();
    for (const [, entry, data] of header.matchAll(pattern)) {
      const path = join(root, entry + ext);
      assert.ok(!files.has(entry));
      writeFileSync(path, Buffer.from(data.trim().split(',').slice(0, -1).map(Number)));
      files.set(entry, path);
    }
    return files;
  }
  const dxil = unpack('dxil', '.dxil');
  await t.test('DXC reopens eight embedded shaders with matching signatures across all five pipelines', () => {
    const signatures = new Map();
    for (const [entry, path] of dxil) {
      const listing = execFileSync(dxc, ['-dumpbin', path], { encoding: 'utf8', maxBuffer: 8 << 20 });
      assert.ok(listing.includes('EntryFunctionName: ' + entry));
      assert.ok(!signatures.has(entry));
      signatures.set(entry, signature(listing, entry.startsWith('vs_') ? 'Output' : 'Input'));
    }
    assert.equal(signatures.size, 8);
    for (const [name, { vertex, fragment }] of pairs) {
      const inputs = signatures.get(fragment.entry), outputs = signatures.get(vertex.entry);
      assert.ok(inputs.length && inputs.every(field => outputs.includes(field)), 'Incompatible DXIL signatures for ' + name);
    }
    assert.equal(header.match(/&hirsel_ui_d3d12_vs_scene,/g).length, 3);
    assert.equal(header.match(/static const HirselUiD3D12Program /g).length, 5);
    build(output, products);
    assert.equal(readFileSync(output, 'utf8'), header);
  });

  await t.test('embedded root signatures fit both stages and reject the wrong pipeline', () => {
    const roots = unpack('root', '.rs');
    assert.equal(roots.size, 5);
    for (const [name, { vertex, fragment }] of pairs) {
      for (const stage of [vertex, fragment]) {
        execFileSync(dxc, ['-dumpbin', '-verifyrootsignature', roots.get(name), dxil.get(stage.entry)]);
      }
    }
    const invalid = spawnSync(dxc, ['-dumpbin', '-verifyrootsignature', roots.get('opaque'), dxil.get('fs_scene')]);
    assert.ifError(invalid.error);
    assert.equal(invalid.signal, null);
    assert.notEqual(invalid.status, 0);
    assert.match(invalid.stderr + invalid.stdout, /not fully bound|not compatible/i);
    const { vertex } = pairs.get('scene');
    assert.equal(vertex.fields.length, 7);
    assert.equal(vertex.d3d12.constants[1], 6);
  });

  function rejected(name, change, reason) {
    const original = readFileSync(file(name));
    try {
      const pair = JSON.parse(original);
      change(pair);
      writeFileSync(file(name), JSON.stringify(pair));
      assert.throws(() => build(output, products), reason);
      assert.equal(readFileSync(output, 'utf8'), header);
      assert.deepEqual(readdirSync(published), ['ui.h']);
    } finally {
      writeFileSync(file(name), original);
    }
  }

  await t.test('a stale input, divergent shared vertex or invalid reflection cannot replace a published set', () => {
    rejected('ui', pair => { pair.inputs[0][2] = '0'.repeat(64); }, /Stale D3D12 inputs/);
    rejected('paint', pair => { pair.vertex.source += '\n'; }, /Conflicting HLSL for vs_scene/);
    rejected('scene', pair => { pair.vertex.d3d12.draw[1]++; }, /Wrong D3D12 root/);
    rejected('post', pair => { pair.fragment.d3d12.resources[0][2]++; }, /interface digest mismatch/);
    rejected('scene', pair => {
      pair.fragment.source = pair.fragment.source.replace(/register\(t([12]),/g,
        (_, slot) => 'register(t' + (3 - Number(slot)) + ',');
    }, /DXIL register mismatch for fs_scene/);
    rejected('post', pair => { pair.fragment.source = pair.fragment.source.replace(/register\(t\d/, 'register(t9'); },
      /DXIL register mismatch for fs_main/);
    rejected('opaque', pair => {
      pair.vertex.source = pair.vertex.source.replace('packoffset(c1.z)', 'packoffset(c1.w)');
    }, /DXIL block size mismatch for vs_opaque/);
    rejected('post', pair => {
      pair.fragment.source = pair.fragment.source.replace('packoffset(c0.z)', 'packoffset(c0.x)');
    }, /DXIL word offset mismatch for fs_main/);
  });

  await t.test('a DXC error in the last shader preserves the previous header and points to the inlined helper', () => {
    let location;
    rejected('post', ({ fragment }) => {
      const [start, , index] = fragment.origins.find(([, , i]) => {
        const [frame, , , , , , generated] = fragment.sites[i];
        return !generated && fragment.frames[frame][0].endsWith('panel_coverage -> geometry.rounded_box');
      });
      const [, , , , line, col] = fragment.sites[index];
      location = 'geometry.hirsel:' + line + ':' + col;
      const bytes = Buffer.from(fragment.source);
      bytes[start] = 64;
      fragment.source = bytes.toString();
    }, error => {
      assert.match(error.message, /DXC failed for fs_main/);
      assert.match(error.message, /fs_main\.hlsl:\d+:\d+: error:/);
      assert.ok(error.message.includes(location + ': note: expression in fs_main -> composite -> panel_coverage -> geometry.rounded_box'));
      assert.ok(error.message.match(/note: called from here/g)?.length >= 3);
      return true;
    });
  });
});
