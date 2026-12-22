import test from 'node:test';
import assert from 'node:assert/strict';
import { createPresenter } from './presenter.js';

let seed = 1;
const below = (n) => (seed = (seed * 48271) % 2147483647) % n;

// The machine's side: a scene that changes, sent as the runs that differ.
function machine() {
  const scene = [];
  let sent = [];
  const stores = { outlines: [], images: [] };
  const record = () => Uint32Array.from({ length: 32 }, () => below(0x7fffffff));
  const bytesOf = (words, pad = 0) => {
    const out = new Uint8Array(pad + words.length * 4);
    const v = new DataView(out.buffer);
    words.forEach((w, i) => v.setUint32(pad + i * 4, w, true));
    return out.subarray(pad);
  };
  return {
    scene,
    stores,
    frame(grow = 0) {
      for (let i = 0; i < grow; i++) scene.push(record());
      for (let i = below(6); i > 0; i--) {
        const at = below(scene.length + 1);
        const op = below(4);
        if (op === 0) scene.splice(at, 0, record());
        else if (op === 1) scene.splice(at, 1 + below(20));
        else if (scene.length) scene[at % scene.length] = record();
      }
      const runs = [];
      const words = [];
      scene.forEach((r, i) => {
        if (sent[i] === r) return;
        if (runs.length && runs.at(-2) + runs.at(-1) === i) runs[runs.length - 1]++;
        else runs.push(i, 1);
        words.push(...r);
      });
      sent = scene.slice();
      const { outlines, images } = stores;
      const more = (store) => {
        const from = store.length;
        for (let i = below(300); i > 0; i--) store.push(below(0x7fffffff));
        return from;
      };
      const imageRuns = [];
      const imageWords = [];
      for (let i = below(3); i > 0 && images.length > 0; i--) {
        const first = below(images.length);
        const count = 1 + below(Math.min(40, images.length - first));
        for (let k = first; k < first + count; k++) images[k] = below(0x7fffffff);
        imageRuns.push(first, count);
      }
      const known = more(images);
      if (images.length > known) imageRuns.push(known, images.length - known);
      for (let i = 0; i < imageRuns.length; i += 2) {
        imageWords.push(...images.slice(imageRuns[i], imageRuns[i] + imageRuns[i + 1]));
      }
      const outlinesFrom = more(outlines);
      return {
        rendered: true,
        instance_count: scene.length,
        instance_runs_le: bytesOf(runs, 4),
        instances_le: bytesOf(words, 2),
        outlines_offset_words: outlinesFrom,
        outlines_le: bytesOf(outlines.slice(outlinesFrom)),
        images_runs_le: bytesOf(imageRuns, 4),
        images_le: bytesOf(imageWords, 2),
        width: 800, height: 600, scale: 1, bg_r: 0, bg_g: 0, bg_b: 0,
      };
    },
  };
}

// A renderer that has only what it was handed as changed.
function fakeRenderer(backend) {
  const held = { instances: [], outlines: [], images: [] };
  let lose;
  return {
    backend,
    held,
    draws: 0,
    lost: backend === 'WebGPU' ? new Promise((done) => { lose = done; }) : undefined,
    lose: () => lose({ reason: 'unknown' }),
    render(scene) {
      this.draws++;
      for (const name of Object.keys(held)) {
        held[name].length = Math.min(held[name].length, scene[name].length);
        for (const [start, end] of scene[name].take()) {
          for (let i = start; i < end; i++) held[name][i] = scene[name].words[i];
        }
      }
    },
  };
}

function holdsAll(renderer, m) {
  assert.deepEqual(renderer.held.instances, m.scene.flatMap((r) => [...r]));
  assert.deepEqual(renderer.held.outlines, m.stores.outlines);
  assert.deepEqual(renderer.held.images, m.stores.images);
}

const settle = () => new Promise((done) => setImmediate(done));

test('a renderer holds the scene from changes alone, and a new one gets all of it', async (t) => {
  t.mock.method(console, 'warn', () => {});
  const canvas = new EventTarget();
  const made = [];
  let failures = 0;
  const presenter = await createPresenter({
    canvas,
    webGpu: async () => {
      if (failures-- > 0) throw new Error('no adapter');
      made.push(fakeRenderer('WebGPU'));
      return made.at(-1);
    },
    webGl2: () => assert.fail('WebGPU was there'),
    size: () => [800, 600],
    sleep: settle,
  });
  const m = machine();
  for (let round = 0; round < 6; round++) {
    for (let i = 0; i < 30; i++) {
      presenter.present(m.frame(i === 10 ? 200 : 0));
      holdsAll(made.at(-1), m);
    }
    // Frames go on arriving while there is nothing to draw them with.
    const old = made.at(-1);
    failures = round;
    old.lose();
    await Promise.resolve();
    const drawn = old.draws;
    for (let i = 0; i < 3; i++) presenter.present(m.frame());
    assert.equal(old.draws, drawn);
    for (let i = 0; i < 20 && made.at(-1) === old; i++) await settle();
    await settle();
    // The new one draws without waiting for the next frame.
    assert.notEqual(made.at(-1), old);
    assert.equal(made.at(-1).draws, 1);
    holdsAll(made.at(-1), m);
  }
});

test('a WebGL2 context that is lost comes back with everything', async () => {
  const canvas = new EventTarget();
  const made = [];
  const presenter = await createPresenter({
    canvas,
    webGpu: null,
    webGl2: () => {
      made.push(fakeRenderer('WebGL2'));
      return made.at(-1);
    },
    size: () => [800, 600],
  });
  const m = machine();
  for (let i = 0; i < 5; i++) presenter.present(m.frame(5));
  const lost = new Event('webglcontextlost', { cancelable: true });
  canvas.dispatchEvent(lost);
  assert.ok(lost.defaultPrevented);
  presenter.present(m.frame());
  assert.equal(made[0].draws, 5);
  canvas.dispatchEvent(new Event('webglcontextrestored'));
  assert.equal(made.length, 2);
  holdsAll(made[1], m);
});
