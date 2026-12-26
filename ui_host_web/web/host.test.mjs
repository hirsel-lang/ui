import test from 'node:test';
import assert from 'node:assert/strict';
import { getEventListeners } from 'node:events';
import { mountHirselApp } from './host.js';
import { A11Y_WORDS, FLAG, ROLE } from './a11y_dom.js';
import { createPresenter } from './presenter.js';

const returned = value => ({ tag: 'Returned', value });
const section = Buffer.from('\x11hirsel.compute.v2{"descriptor":{"wireBytes":5000}}');
const wasm = Buffer.concat([Buffer.from([0, 97, 115, 109, 1, 0, 0, 0, 0, section.length]), section]);

class Element extends EventTarget {
  style = {};
  attrs = new Map();
  children = [];
  getAttribute(k) { return this.attrs.get(k) ?? null; }
  setAttribute(k, v) { this.attrs.set(k, v); }
  removeAttribute(k) { this.attrs.delete(k); }
  insertBefore(el) { this.children.push(el); el.parent = this; }
  remove() { this.parent.children.splice(this.parent.children.indexOf(this), 1); }
  emit(type, data) {
    const event = Object.assign(new Event(type, { cancelable: true }), data);
    this.dispatchEvent(event);
    return event.defaultPrevented;
  }
}

class Canvas extends Element {
  width = 640;
  height = 480;
  capture = null;
  getBoundingClientRect() { return { left: 10, top: 20, width: 640, height: 480 }; }
  getContext() { return new Proxy({}, { get: () => () => true }); }
  setPointerCapture(id) { this.capture = id; }
  hasPointerCapture(id) { return this.capture === id; }
  releasePointerCapture(id) {
    assert.equal(this.capture, id);
    this.capture = null;
    this.emit('lostpointercapture', { pointerId: id });
  }
}

function frame() {
  const words = new Uint32Array(A11Y_WORDS);
  words.set([7, ROLE.BUTTON, FLAG.CLICKABLE]);
  words.set([1, 2, 3], 20);
  return {
    a11y_dirty: true, a11y_focused_id: 7,
    a11y_nodes_le: new Uint8Array(words.buffer), a11y_utf8: new Uint8Array(),
    notify_posts: [], notify_removes: [], notify_permission: 0,
  };
}

function page() {
  const pending = new Map();
  let next = 0;
  const media = new Element();
  const imeInput = new Element();
  const a11yRoot = new Element();
  const win = Object.assign(new Element(), {
    location: { search: '?renderer=webgl2' }, matchMedia: () => media,
  });
  Object.assign(globalThis, {
    window: win, document: { createElement: () => new Element() },
    fetch: async () => new Response(wasm),
    requestAnimationFrame(fn) { pending.set(next, fn); return next++; },
    cancelAnimationFrame(id) { pending.delete(id); },
    ResizeObserver: class {
      constructor(fn) { this.resize = fn; }
      observe(el) { el.observer = this; }
      disconnect() { this.disconnected = true; }
    },
  });
  function flush() {
    assert.equal(pending.size, 1);
    const [[id, fn]] = pending;
    pending.delete(id);
    fn(100);
  }
  async function mount(options = {}) {
    const canvas = new Canvas();
    const batches = [];
    const output = frame();
    const web = { step(batch) { batches.push(batch); return returned(output); } };
    const machine = {
      step: { web }, held: 0, closes: 0,
      close() {
        this.closes++;
        if (canvas.observer) assert.ok(canvas.observer.disconnected);
        assert.equal(pending.size, 0);
        for (const [target, names] of [
          [win, 'keydown keyup paste beforeunload'], [media, 'change'],
          [imeInput, 'compositionstart compositionupdate compositionend input'],
          [canvas, 'pointerdown pointermove pointerup pointercancel pointerleave lostpointercapture wheel contextmenu webglcontextlost webglcontextrestored'],
        ]) {
          for (const name of names.split(' ')) assert.deepEqual(getEventListeners(target, name), [], name);
        }
      },
    };
    const sdkModule = { load: async () => ({ open: { web: { open: () => returned(machine) } } }) };
    const app = await mountHirselApp({ canvas, imeInput, a11yRoot, sdkModule, ...options });
    return { ...app, canvas, batches, output };
  }
  return { win, imeInput, a11yRoot, media, pending, flush, mount };
}

test('dispose, replace the canvas and reuse the window, IME and accessibility root', async () => {
  const { win, imeInput, a11yRoot, media, pending, flush, mount } = page();
  const paste = () => win.emit('paste', { clipboardData: { getData: () => 'pasted' } });
  const first = await mount();
  win.emit('keydown', { key: 'A' });
  flush();
  const staleButton = a11yRoot.children[0];
  const [click] = getEventListeners(staleButton, 'click');
  first.canvas.emit('pointerdown', { pointerId: 4, button: 0 });
  const [lateFrame] = pending.values();
  first.dispose();
  first.dispose();
  assert.equal(first.machine.closes, 1);
  assert.equal(first.canvas.capture, null);
  assert.equal(a11yRoot.children.length, 0);
  assert.equal(imeInput.getAttribute('aria-activedescendant'), null);
  assert.equal(paste(), false);
  assert.equal(first.canvas.emit('wheel'), false);

  const live = await mount();
  flush();
  first.canvas.width = 1;
  first.canvas.observer.resize();
  assert.equal(first.canvas.width, 1);
  first.schedule();
  lateFrame(200);
  click(new Event('click'));
  assert.equal(staleButton.emit('click'), false);
  assert.equal(pending.size, 0);
  win.emit('keydown', { key: 'B' });
  win.emit('keyup', { key: 'B' });
  assert.equal(paste(), true);
  imeInput.emit('compositionend', { data: '字' });
  assert.equal(a11yRoot.children[0].emit('click'), true);
  media.matches = true;
  media.emit('change');
  flush();
  assert.equal(first.batches.length, 1);
  assert.deepEqual(live.batches[1], [
    { tag: 'EvKeyDown', values: [66, 66, 0] }, { tag: 'EvKeyUp', values: [66, 0] },
    { tag: 'EvPaste', value: 'pasted' }, { tag: 'EvImeCommit', value: '字' },
    { tag: 'EvAccessible', values: [7, 1, 2, 3, 0] }, { tag: 'EvReduceMotion', value: true },
  ]);
  live.schedule();
  win.emit('beforeunload');
  live.dispose();
  assert.equal(live.machine.closes, 1);
  assert.equal(first.machine.closes, 1);
});

test('the first terminal event wins for each captured gesture, including reused pointer IDs', async () => {
  const { mount, flush } = page();
  const { canvas, batches, dispose } = await mount();
  flush();
  const events = ['pointerup', 'pointercancel', 'lostpointercapture', 'pointerleave'];
  const touch = { pointerId: 5, pointerType: 'touch', button: 0, clientX: 20, clientY: 40 };
  for (const first of events) {
    for (const second of events) {
      canvas.emit('pointerdown', touch);
      canvas.emit('pointermove', { ...touch, clientX: 26 });
      canvas.emit('lostpointercapture', { pointerId: 6 });
      canvas.emit('pointercancel', { pointerId: 6 });
      if (first === 'lostpointercapture') canvas.capture = null;
      canvas.emit(first, touch);
      canvas.emit(second, touch);
      canvas.emit('lostpointercapture', touch);
      flush();
      const expected = [
        { tag: 'EvPointerDown', values: [10, 20, 0, 0, 1] },
        { tag: 'EvPointerMove', values: [16, 20] },
      ];
      if (first === 'pointerup') expected.push({ tag: 'EvPointerUp', values: [10, 20, 0, 0] });
      if (first !== 'pointerup' || second === 'pointerleave') expected.push({ tag: 'EvPointerLeave' });
      assert.deepEqual(batches.at(-1), expected, [first, second].join(' then '));
      assert.equal(canvas.capture, null);
    }
  }
  dispose();
});

test('dispose before the first frame cancels request ID zero and skips an already retired machine', async () => {
  const { mount, pending, win } = page();
  const app = await mount();
  const late = pending.get(0);
  app.machine.retired = true;
  app.dispose();
  assert.equal(pending.size, 0);
  assert.ok(app.canvas.observer.disconnected);
  late(100);
  win.emit('beforeunload');
  assert.equal(app.machine.closes, 0);
  assert.deepEqual(app.batches, []);
});

test('dispose from afterStep prevents DOM updates and new frames', async () => {
  const { mount, flush, pending, a11yRoot } = page();
  const app = await mount({ afterStep: () => app.dispose() });
  app.output.wants_frames = true;
  app.output.title = 'stale';
  flush();
  assert.equal(app.machine.closes, 1);
  assert.equal(document.title, undefined);
  assert.equal(a11yRoot.children.length, 0);
  assert.equal(pending.size, 0);
});

test('notification callbacks and late permission cannot reach a disposed app', async () => {
  const { win, mount, pending, flush } = page();
  const shown = [];
  let answer;
  win.Notification = class {
    static permission = 'granted';
    static requestPermission(done) { answer = done; }
    constructor() { shown.push(this); }
    close() { this.closed = true; }
  };
  const app = await mount();
  app.output.notify_posts = [{ id: 'one' }];
  flush();
  const [note] = shown;
  const click = note.onclick;
  win.Notification.permission = 'default';
  app.output.notify_posts = [{ id: 'two' }];
  app.schedule();
  flush();
  app.dispose();
  assert.ok(note.closed);
  assert.equal(note.onclick, null);
  click();
  win.Notification.permission = 'granted';
  answer();
  await new Promise(resolve => setImmediate(resolve));
  assert.equal(shown.length, 1);
  assert.equal(pending.size, 0);
});

test('GPU recovery stops if the mount closes during its retry delay', async () => {
  const controller = new AbortController();
  const { promise: lost, resolve: lose } = Promise.withResolvers();
  const { promise: waiting, resolve: wait } = Promise.withResolvers();
  const { promise: timer, resolve: resume } = Promise.withResolvers();
  let opens = 0;
  await createPresenter({
    canvas: new Canvas(), signal: controller.signal,
    webGpu: async () => ++opens === 1 ? { lost } : {},
    sleep: () => { wait(); return timer; },
  });
  lose();
  await waiting;
  controller.abort();
  resume();
  await timer;
  assert.equal(opens, 1);
});
