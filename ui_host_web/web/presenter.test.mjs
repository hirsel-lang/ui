import test from 'node:test';
import assert from 'node:assert/strict';
import { getEventListeners } from 'node:events';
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

test('only publish a replacement canvas after WebGL2 takes it and restore on that canvas', async t => {
  t.mock.method(console, 'warn', () => {});
  const original = new EventTarget();
  const replacement = new EventTarget();
  let mounted = original;
  original.cloneNode = () => replacement;
  original.replaceWith = target => { mounted = target; };
  const options = {
    canvas: original, size: () => [800, 600],
    webGpu: async () => { throw Error('configure failed'); },
  };
  await assert.rejects(createPresenter({ ...options, webGl2: () => null }), /WebGL2 is not available/);
  assert.equal(mounted, original);
  const ready = fakeRenderer('WebGL2');
  const early = await createPresenter({ ...options, webGl2: canvas => {
    assert.equal(canvas, original);
    return ready;
  } });
  assert.equal(early.canvas, original);
  const made = [];
  const presenter = await createPresenter({ ...options, webGl2: canvas => {
    if (canvas === original) return null;
    assert.equal(canvas, replacement);
    if (!made.length) assert.equal(mounted, original);
    made.push(fakeRenderer('WebGL2'));
    return made.at(-1);
  } });
  assert.equal(mounted, replacement);
  assert.equal(presenter.canvas, replacement);
  const m = machine();
  presenter.present(m.frame(10));
  const lost = new Event('webglcontextlost', { cancelable: true });
  replacement.dispatchEvent(lost);
  assert(lost.defaultPrevented);
  assert.equal(presenter.present(m.frame(1)), false);
  replacement.dispatchEvent(new Event('webglcontextrestored'));
  assert.equal(made.length, 2);
  holdsAll(made[1], m);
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

// Advance only the presenter's delay. No wall clock or browser task ordering is involved.
async function recovery(t, open, hidden = false) {
  const page = Object.assign(new EventTarget(), { hidden });
  const canvas = Object.assign(new EventTarget(), { ownerDocument: page });
  const timers = new Set();
  t.mock.method(globalThis, 'setTimeout', (fire, ms) => {
    const timer = { fire, ms };
    timers.add(timer);
    return timer;
  });
  t.mock.method(globalThis, 'clearTimeout', id => timers.delete(id));
  t.mock.method(console, 'warn', () => {});
  const controller = new AbortController();
  t.after(() => controller.abort());
  let attempts = 0;
  const presenter = await createPresenter({
    canvas, signal: controller.signal, size: () => [800, 600],
    webGpu: () => open(attempts++), webGl2: () => assert.fail('Unexpected fallback'),
  });
  return {
    presenter,
    abort: () => controller.abort(),
    get attempts() { return attempts; },
    get listeners() { return getEventListeners(page, 'visibilitychange').length; },
    get delays() { return Array.from(timers, t => t.ms); },
    async hide(value) {
      page.hidden = value;
      page.dispatchEvent(new Event('visibilitychange'));
      await settle();
    },
    async fire(delay) {
      assert.deepEqual(this.delays, [delay]);
      const [timer] = timers;
      timers.delete(timer);
      timer.fire();
      await settle();
    },
  };
}

function device(failed = false) {
  const renderer = fakeRenderer('WebGPU');
  renderer.disposals = 0;
  renderer.dispose = () => renderer.disposals++;
  if (failed) {
    const render = renderer.render.bind(renderer);
    renderer.render = scene => { render(scene); return false; };
  }
  return renderer;
}

test('a failed draw and late loss share one retry, even when the first replacement cannot draw', async t => {
  const first = device(true), second = device(true), last = device();
  const app = await recovery(t, i => [first, second, last][i]);
  const m = machine();
  const submitted = [];
  const trace = { submitted: (...args) => submitted.push(args) };
  assert.equal(app.presenter.present(m.frame(10), trace), false);
  assert.deepEqual(submitted, [[false]]);
  assert.equal(first.disposals, 1);
  first.lose();
  await settle();
  assert.equal(app.presenter.backend, 'Restoring the GPU');
  assert.equal(app.presenter.present(m.frame(4), trace), false);
  await app.fire(0);
  assert.equal(second.disposals, 1);
  second.lose();
  await settle();
  assert.equal(app.presenter.present(m.frame(3), trace), false);
  await app.fire(250);
  assert.equal(app.attempts, 3);
  assert.equal(last.draws, 1);
  holdsAll(last, m);
  assert.deepEqual(submitted, [[false], [false], [false]]);
  assert.equal(app.presenter.present(m.frame(), trace), true);
  assert.deepEqual(submitted.at(-1), [true, undefined]);
  holdsAll(last, m);
  assert.deepEqual(app.delays, []);
  assert.equal(app.listeners, 0);
  app.abort();
  assert.deepEqual([first, second, last].map(r => r.disposals), [1, 1, 1]);
});

test('hidden loss and an interrupted backoff wait for visibility without polling', async t => {
  const first = device(), last = device();
  const app = await recovery(t, i => {
    if (i === 1) throw Error('adapter unavailable');
    return i ? last : first;
  }, true);
  const m = machine();
  app.presenter.present(m.frame(4));
  first.lose();
  await settle();
  assert.deepEqual(app.delays, []);
  assert.equal(app.listeners, 1);
  assert.equal(app.attempts, 1);
  assert.equal(first.disposals, 1);
  await app.hide(false);
  assert.equal(app.attempts, 2);
  assert.deepEqual(app.delays, [250]);
  await app.hide(true);
  assert.deepEqual(app.delays, []);
  assert.equal(app.listeners, 1);
  app.presenter.present(m.frame(7));
  await app.hide(false);
  assert.equal(app.attempts, 3);
  assert.equal(last.draws, 1);
  holdsAll(last, m);
  assert.equal(app.listeners, 0);
  assert.deepEqual(app.delays, []);
});

for (const hidden of [false, true]) {
  test('abort removes the ' + (hidden ? 'visibility wait' : 'retry timer') + ' immediately', async t => {
    const old = device();
    const app = await recovery(t, () => old, hidden);
    old.lose();
    await settle();
    assert.deepEqual(app.delays, hidden ? [] : [0]);
    app.abort();
    assert.deepEqual(app.delays, []);
    assert.equal(app.listeners, 0);
    await app.hide(false);
    assert.equal(app.attempts, 1);
    assert.equal(old.disposals, 1);
  });
}

test('closing a mount disposes a replacement that arrives after abort', async t => {
  const old = device(), next = device();
  const pending = Promise.withResolvers();
  const app = await recovery(t, i => i ? pending.promise : old);
  app.presenter.present(machine().frame(3));
  old.lose();
  await settle();
  await app.fire(0);
  await app.hide(true);
  app.abort();
  pending.resolve(next);
  await settle();
  assert.equal(next.disposals, 1);
  assert.equal(next.draws, 0);
  assert.equal(app.listeners, 0);
  assert.deepEqual(app.delays, []);
  assert.equal(app.attempts, 2);
});

test('a device requested before hiding cannot redraw or restart retries in the background', async t => {
  const old = device(), hidden = device(), visible = device();
  const pending = Promise.withResolvers();
  const app = await recovery(t, i => [old, pending.promise, visible][i]);
  const m = machine();
  app.presenter.present(m.frame(3));
  old.lose();
  await settle();
  await app.fire(0);
  await app.hide(true);
  pending.resolve(hidden);
  await settle();
  assert.equal(hidden.disposals, 1);
  assert.equal(hidden.draws, 0);
  assert.equal(app.attempts, 2);
  assert.deepEqual(app.delays, []);
  app.presenter.present(m.frame(1));
  await app.hide(false);
  assert.equal(app.attempts, 3);
  assert.equal(visible.draws, 1);
  holdsAll(visible, m);
  assert.equal(app.listeners, 0);
});
