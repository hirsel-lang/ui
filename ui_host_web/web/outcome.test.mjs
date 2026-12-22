// Run: node --test ui_host_web/web/outcome.test.mjs
import test from 'node:test';
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { fileURLToPath } from 'node:url';

const src = readFileSync(fileURLToPath(new URL('./outcome.js', import.meta.url)), 'utf8');
const { wireLimit, unwrapOutcome } =
  await import(`data:text/javascript;base64,${Buffer.from(src).toString('base64')}`);

test('the limit is found behind sections longer than one length byte', () => {
  const section = (name, body) => {
    const bytes = Buffer.concat([Buffer.from([name.length]), Buffer.from(name), Buffer.from(body)]);
    return Buffer.concat([Buffer.from([0, (bytes.length & 127) | 128, bytes.length >> 7]), bytes]);
  };
  const wasm = Buffer.concat([
    Buffer.from([0, 0x61, 0x73, 0x6d, 1, 0, 0, 0]),
    section('other', 'x'.repeat(300)),
    section('hirsel.compute.v2', JSON.stringify({ descriptor: { wireBytes: 5000 }, sha256: 'é'.repeat(64) })),
  ]);
  assert.ok(WebAssembly.validate(wasm));
  assert.equal(wireLimit(wasm), 5000);
});

test('a refusal names what to change, and one with 64-bit numbers is still told', () => {
  const refused = (error) => () => unwrapOutcome('step', { tag: 'Refused', error }, 5000);
  assert.throws(refused({ kind: 'WireLimit' }), /5000 bytes.*wire_bytes/);
  assert.throws(refused({ kind: 'Truncated', offset: 12n }), /Truncated.*12/);
});
