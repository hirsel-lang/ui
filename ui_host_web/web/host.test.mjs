import test from 'node:test';
import assert from 'node:assert/strict';
import { getEventListeners } from 'node:events';
import { readFileSync } from 'node:fs';
import { mountHirselApp } from './host.js';
import { A11Y_WORDS, FLAG, ROLE } from './a11y_dom.js';
import { createPresenter } from './presenter.js';

function parseWebEventSchema() {
  const src = readFileSync(new URL('../protocol.hirsel', import.meta.url), 'utf8');
  const match = src.match(/pub type WebEvent:\s*codec\s*=([\s\S]*?)\n\npub type /);
  assert.ok(match, 'WebEvent definition must exist in ui_host_web/protocol.hirsel');
  const cleaned = match[1].replace(/\/\/[^\n]*/g, '');
  const schema = new Map();
  for (const raw of cleaned.split('|')) {
    const item = raw.trim();
    if (!item) continue;
    const named = item.match(/^([A-Za-z0-9_]+)\s*\(([\s\S]*)\)$/);
    if (named) {
      let body = named[2];
      if (body === 'ui_core.root.Contact') {
        const root = readFileSync(new URL('../../ui_core/root.hirsel', import.meta.url), 'utf8');
        body = root.match(/pub type Contact: codec \{([^}]+)\}/)[1];
      }
      const fields = body.split(',').map((f) => f.trim()).filter(Boolean).map((f) => {
        const pair = f.match(/^([a-z0-9_]+)\s*:\s*(.+)$/);
        assert.ok(pair, `unrecognized WebEvent field: ${f}`);
        return [pair[1], pair[2].trim()];
      });
      schema.set(named[1], fields);
    } else {
      assert.match(item, /^[A-Za-z0-9_]+$/, `unrecognized WebEvent variant: ${item}`);
      schema.set(item, []);
    }
  }
  assert.ok(schema.size > 0, 'WebEvent schema must not be empty');
  return schema;
}

const WEB_EVENT_SCHEMA = parseWebEventSchema();

function assertFieldType(val, type, ctx) {
  switch (type) {
    case 'f32':
      assert.equal(typeof val, 'number', `${ctx}: expected f32 number`);
      assert.ok(Number.isFinite(val), `${ctx}: expected finite f32`);
      return;
    case 'u64':
      assert.equal(typeof val, 'bigint');
      assert.ok(val >= 0n && val <= 0xffffffffffffffffn);
      return;
    case 'PointerKind':
    case 'Phase':
      assert.deepEqual(Object.keys(val), ['tag']);
      assert.ok((type === 'PointerKind' ? ['Touch', 'Pen', 'Mouse'] : ['Began', 'Moved', 'Ended', 'Cancelled']).includes(val.tag));
      return;
    case 'u32':
      assert.ok(Number.isInteger(val) && val >= 0 && val <= 0xffffffff, `${ctx}: expected u32 integer, got ${val}`);
      return;
    case 'bool':
      assert.equal(typeof val, 'boolean', `${ctx}: expected bool`);
      return;
    case 'String':
      assert.equal(typeof val, 'string', `${ctx}: expected String`);
      return;
    case 'List[WebPair]':
      assert.ok(Array.isArray(val), `${ctx}: expected List[WebPair]`);
      for (const pair of val) {
        assert.ok(pair && typeof pair === 'object' && !Array.isArray(pair), `${ctx}: expected WebPair object`);
        assert.deepEqual(Object.keys(pair).sort(), ['key', 'value'], `${ctx}: WebPair keys`);
        assert.equal(typeof pair.key, 'string', `${ctx}: WebPair.key`);
        assert.equal(typeof pair.value, 'string', `${ctx}: WebPair.value`);
      }
      return;
    default:
      assert.fail(`${ctx}: unsupported WebEvent field type ${type}`);
  }
}

function assertWebEventShape(ev) {
  assert.ok(ev && typeof ev === 'object' && !Array.isArray(ev), 'WebEvent must be an object');
  assert.ok(WEB_EVENT_SCHEMA.has(ev.tag), `unknown WebEvent tag: ${ev.tag}`);
  assert.equal(Object.hasOwn(ev, 'values'), false, `${ev.tag}: positional values array is forbidden`);
  const fields = WEB_EVENT_SCHEMA.get(ev.tag);
  if (fields.length === 0) {
    assert.equal(Object.hasOwn(ev, 'value'), false, `${ev.tag}: unit variant must not carry value`);
    assert.deepEqual(Object.keys(ev), ['tag'], `${ev.tag}: unit variant keys`);
    return;
  }
  assert.equal(Object.hasOwn(ev, 'value'), true, `${ev.tag}: named variant must carry value object`);
  assert.deepEqual(Object.keys(ev).sort(), ['tag', 'value'], `${ev.tag}: named variant outer keys`);
  assert.ok(ev.value && typeof ev.value === 'object' && !Array.isArray(ev.value), `${ev.tag}: value must be an object`);
  assert.deepEqual(
    Object.keys(ev.value).sort(),
    fields.map(([name]) => name).sort(),
    `${ev.tag}: named field keys must match protocol.hirsel`,
  );
  for (const [name, type] of fields) {
    assert.equal(Object.hasOwn(ev.value, name), true, `${ev.tag}.${name}: missing own property`);
    assertFieldType(ev.value[name], type, `${ev.tag}.${name}`);
  }
}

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
  insertBefore(el, before) {
    if (el.parent) el.remove();
    this.children.splice(before ? this.children.indexOf(before) : this.children.length, 0, el);
    el.parent = this;
  }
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
  rect = { left: 10, top: 20, width: 640, height: 480 };
  captures = new Set();
  getBoundingClientRect() { return this.rect; }
  getContext() { return new Proxy({}, { get: () => () => true }); }
  setPointerCapture(id) { this.captures.add(id); }
  hasPointerCapture(id) { return this.captures.has(id); }
  releasePointerCapture(id) {
    assert.ok(this.captures.delete(id));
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
  const mediaQueries = new Map([['(prefers-reduced-motion: reduce)', media]]);
  const imeInput = new Element();
  const a11yRoot = new Element();
  const win = Object.assign(new Element(), {
    location: { search: '?renderer=webgl2' },
    matchMedia: (query) => {
      if (!mediaQueries.has(query)) mediaQueries.set(query, new Element());
      return mediaQueries.get(query);
    },
    focus() {},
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
    const web = {
      step(batch) {
        for (const ev of batch) assertWebEventShape(ev);
        batches.push(batch);
        return returned(output);
      },
    };
    const machine = {
      step: { modules: { web: { entries: web } } }, held: 0, closes: 0,
      close() {
        this.closes++;
        if (canvas.observer) assert.ok(canvas.observer.disconnected);
        assert.equal(pending.size, 0);
        for (const [target, names] of [
          [win, 'keydown keyup copy cut paste pagehide pageshow beforeunload'],
          ...[...mediaQueries.values()].map((m) => [m, 'change']),
          [imeInput, 'compositionstart compositionupdate compositionend beforeinput input'],
          [canvas, 'pointerdown pointermove pointerup pointercancel pointerleave lostpointercapture wheel contextmenu click webglcontextlost webglcontextrestored'],
        ]) {
          for (const name of names.split(' ')) assert.deepEqual(getEventListeners(target, name), [], name);
        }
      },
    };
    const wasmDigest = '9a'.repeat(32);
    const sdkModule = { async load(source, { digest }) {
      assert.equal(digest, wasmDigest);
      return { open: { modules: { web: { entries: { open: () => returned(machine) } } } } };
    } };
    const app = await mountHirselApp({ canvas, imeInput, a11yRoot, sdkModule, wasmDigest, ...options });
    return { ...app, canvas, batches, output };
  }
  return { win, imeInput, a11yRoot, media, mediaQueries, pending, flush, mount };
}

test('a missing or invalid UI font stops the mount with a diagnostic', async () => {
  const { mount } = page();
  const setup = web => {
    web.stage_font_chunk = () => returned(1);
    web.commit_font = () => returned(0);
    return returned(0);
  };
  await assert.rejects(mount({ setup }), /No UI font supplied/);
  await assert.rejects(mount({ setup, fonts: ['broken.ttf'] }), /Could not register font broken.ttf/);
  const original = globalThis.fetch;
  globalThis.fetch = async url => url === 'absent.ttf' ? new Response('', { status: 404 }) : original(url);
  try {
    await assert.rejects(mount({ setup, fonts: ['absent.ttf'] }), /absent.ttf .*404/);
  } finally {
    globalThis.fetch = original;
  }
});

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
  assert.equal(first.canvas.captures.size, 0);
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
    { tag: 'EvKeyDown', value: { codepoint: 66, key_code: 66, mods: 0 } },
    { tag: 'EvKeyUp', value: { key_code: 66, mods: 0 } },
    { tag: 'EvPaste', value: { text: 'pasted' } },
    { tag: 'EvImeCommit', value: { text: '字' } },
    { tag: 'EvAccessible', value: { node: 7, incarnation: 1, revision_low: 2, revision_high: 3, action: 0 } },
    { tag: 'EvReduceMotion', value: { on: true } },
  ]);
  live.schedule();
  win.emit('pagehide', { persisted: false });
  live.dispose();
  assert.equal(live.machine.closes, 1);
  assert.equal(first.machine.closes, 1);
});

test('the first terminal event wins for each captured gesture, including reused pointer IDs', async () => {
  const { mount, flush } = page();
  const { canvas, batches, dispose } = await mount();
  flush();
  const events = ['pointerup', 'pointercancel', 'lostpointercapture', 'pointerleave'];
  const touch = { pointerId: 5, pointerType: 'touch', pressure: 0.6, button: 0, clientX: 20, clientY: 40 };
  for (const first of events) {
    for (const second of events) {
      canvas.emit('pointerdown', touch);
      canvas.emit('pointermove', { ...touch, clientX: 26 });
      canvas.emit('lostpointercapture', { pointerId: 6 });
      canvas.emit('pointercancel', { pointerId: 6 });
      if (first === 'lostpointercapture') canvas.captures.delete(5);
      canvas.emit(first, touch);
      canvas.emit(second, touch);
      canvas.emit('lostpointercapture', touch);
      flush();
      const contact = (phase, x) => ({ tag: 'EvContact', value: {
        id: 5n, kind: { tag: 'Touch' }, phase: { tag: phase }, x, y: 20, pressure: 0.6, mods: 0,
      } });
      const expected = [contact('Began', 10), contact('Moved', 16),
        contact(first === 'pointerup' ? 'Ended' : 'Cancelled', 10)];
      assert.deepEqual(batches.at(-1), expected, [first, second].join(' then '));
      assert.equal(canvas.captures.size, 0);
    }
  }
  dispose();
});

test('two fingers keep independent capture through moves and cancellation', async () => {
  const { mount, flush } = page();
  const { canvas, batches, dispose } = await mount();
  flush();
  const a = { pointerId: 7, pointerType: 'touch', isPrimary: true, clientX: 20, clientY: 40, pressure: 0.6 };
  const b = { ...a, pointerId: 8, isPrimary: false, clientX: 60 };
  canvas.emit('pointerdown', a);
  canvas.emit('pointerdown', b);
  assert.equal(canvas.captures.size, 2);
  canvas.emit('pointermove', { ...b, clientX: 75 });
  canvas.emit('pointercancel', a);
  canvas.emit('pointerup', a);
  assert.ok(canvas.hasPointerCapture(8));
  canvas.emit('pointerup', b);
  flush();
  assert.deepEqual(batches.at(-1).map(({ value: v }) => [v.id, v.phase.tag, v.x]), [
    [7n, 'Began', 10], [8n, 'Began', 50], [8n, 'Moved', 65],
    [7n, 'Cancelled', 10], [8n, 'Ended', 50],
  ]);
  assert.equal(canvas.captures.size, 0);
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
  win.emit('pagehide', { persisted: false });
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

test('every WebEvent variant declared in protocol.hirsel is emitted with exact named fields', async () => {
  const { win, imeInput, a11yRoot, media, flush, mount } = page();
  const shown = [];
  win.Notification = class {
    static permission = 'granted';
    static requestPermission() { return Promise.resolve('granted'); }
    constructor(title, options) { this.title = title; this.options = options; shown.push(this); }
    close() { this.closed = true; }
  };
  const app = await mount();
  const info = [{ key: 'session', value: 'ses_42' }];
  app.output.notify_posts = [{ id: 'note-1', title: 'Ready', body: 'Done', sound: true, info }];
  app.output.notify_permission = 1;
  flush();

  assert.deepEqual(app.batches[0], [
    { tag: 'EvWireLimit', value: { bytes: 5000 } },
    { tag: 'EvReduceMotion', value: { on: false } },
  ]);
  assert.equal(shown.length, 1);

  // Resize
  app.canvas.rect = { left: 10, top: 20, width: 900, height: 600 };
  win.devicePixelRatio = 2;
  win.getComputedStyle = () => ({ fontSize: "20px" });
  app.canvas.observer.resize();

  // Pointer move, down, up, leave, wheel
  app.canvas.emit('pointermove', { pointerId: 1, clientX: 35, clientY: 50 });
  app.canvas.emit('pointerdown', { pointerId: 1, button: 2, shiftKey: true, ctrlKey: true, detail: 2, clientX: 35, clientY: 50 });
  app.canvas.emit('pointerup', { pointerId: 1, button: 2, shiftKey: true, clientX: 40, clientY: 55 });
  app.canvas.emit('pointerleave', { pointerId: 1 });
  app.canvas.emit('wheel', { clientX: 50, clientY: 60, deltaX: 2, deltaY: -3, deltaMode: 1, altKey: true });

  // Keyboard down/up (printable + command shortcut + navigation)
  win.emit('keydown', { key: 'a', shiftKey: false });
  win.emit('keyup', { key: 'a', shiftKey: false });
  win.emit('keydown', { key: 'f', ctrlKey: true });
  win.emit('keyup', { key: 'f', ctrlKey: true });

  // Accessibility activation
  a11yRoot.children[0].emit('click');

  // Clipboard paste
  win.emit('paste', { clipboardData: { getData: () => 'hello world' } });

  // IME preedit + commit (compositionend and direct insertText)
  imeInput.emit('compositionstart');
  imeInput.emit('compositionupdate', { data: '漢字' });
  imeInput.emit('compositionend', { data: '漢字' });
  imeInput.emit('input', { inputType: 'insertText', data: '🎉' });

  // Notification click (permission was already queued on first flush)
  shown[0].onclick();

  // Reduced motion change
  media.matches = true;
  media.emit('change');

  flush();

  assert.deepEqual(app.batches[1], [
    { tag: 'EvNotifyPermission', value: { code: 0 } },
    { tag: 'EvTextScale', value: { scale: 1.25 } },
    { tag: 'EvResize', value: { width: 900, height: 600, scale: 2 } },
    { tag: 'EvPointerMove', value: { x: 25, y: 30 } },
    { tag: 'EvPointerDown', value: { x: 25, y: 30, button: 1, mods: 3, clicks: 2 } },
    { tag: 'EvPointerUp', value: { x: 30, y: 35, button: 1, mods: 1 } },
    { tag: 'EvPointerLeave' },
    { tag: 'EvWheel', value: { x: 40, y: 40, dx: -48, dy: 72, mods: 4 } },
    { tag: 'EvKeyDown', value: { codepoint: 97, key_code: 65, mods: 0 } },
    { tag: 'EvKeyUp', value: { key_code: 65, mods: 0 } },
    { tag: 'EvKeyDown', value: { codepoint: 0, key_code: 70, mods: 2 } },
    { tag: 'EvKeyUp', value: { key_code: 70, mods: 2 } },
    { tag: 'EvAccessible', value: { node: 7, incarnation: 1, revision_low: 2, revision_high: 3, action: 0 } },
    { tag: 'EvPaste', value: { text: 'hello world' } },
    { tag: 'EvImePreedit', value: { text: '漢字', cursor_start: 6, cursor_end: 6 } },
    { tag: 'EvImeCommit', value: { text: '漢字' } },
    { tag: 'EvImeCommit', value: { text: '🎉' } },
    { tag: 'EvNotifyClick', value: { id: 'note-1', action: '', info } },
    { tag: 'EvReduceMotion', value: { on: true } },
  ]);

  app.output.notify_permission = 0;
  app.output.notify_posts = [];
  const words = new Uint32Array(app.output.a11y_nodes_le.buffer);
  words.set([9, ROLE.SLIDER, FLAG.RANGE | FLAG.INCREMENT]);
  const pen = { pointerId: 7, pointerType: 'pen', pressure: 0.9, clientX: 41, clientY: 28, button: 0 };
  app.canvas.emit('pointerdown', pen);
  app.canvas.emit('pointercancel', pen);
  flush();
  assert.deepEqual(app.batches.at(-1).filter(e => e.tag === 'EvContact').map(e => e.value.phase.tag), ['Began', 'Cancelled']);
  const range = a11yRoot.children.at(-1);
  range.valueAsNumber = 28;
  range.emit('input');
  flush();
  assert.deepEqual(app.batches.at(-1), [
    { tag: 'EvSetValue', value: { node: 9, incarnation: 1, revision_low: 2, revision_high: 3, value: 28 } },
  ]);

  const seenTags = new Set(app.batches.flat().map((ev) => ev.tag));
  assert.deepEqual(
    [...seenTags].sort(),
    [...WEB_EVENT_SCHEMA.keys()].sort(),
    'every WebEvent variant in protocol.hirsel must be covered by browser producers',
  );
  app.dispose();
});

test('queue coalescing preserves named fields for pointer move, wheel, and resize', async () => {
  const { win, flush, mount } = page();
  const app = await mount();
  flush();

  // Consecutive pointer moves coalesce to latest (x, y); intervening key splits them.
  app.canvas.emit('pointermove', { pointerId: 1, clientX: 20, clientY: 30 });
  app.canvas.emit('pointermove', { pointerId: 1, clientX: 55, clientY: 95 });
  win.emit('keydown', { key: 'x' });
  app.canvas.emit('pointermove', { pointerId: 1, clientX: 70, clientY: 110 });

  // Consecutive wheels with identical mods accumulate dx/dy and take latest (x, y).
  // A wheel with different mods starts a separate event, which coalesces with matching follow-ups.
  app.canvas.emit('wheel', { clientX: 30, clientY: 40, deltaX: 5, deltaY: 10, deltaMode: 0 });
  app.canvas.emit('wheel', { clientX: 35, clientY: 45, deltaX: -2, deltaY: 15, deltaMode: 0 });
  app.canvas.emit('wheel', { clientX: 40, clientY: 50, deltaX: 0, deltaY: 4, deltaMode: 0, ctrlKey: true });
  app.canvas.emit('wheel', { clientX: 42, clientY: 52, deltaX: 1, deltaY: 6, deltaMode: 0, ctrlKey: true });

  // Consecutive resizes coalesce to latest (width, height, scale); intervening key splits them.
  app.canvas.rect = { left: 10, top: 20, width: 700, height: 500 };
  win.devicePixelRatio = 1.5;
  app.canvas.observer.resize();
  app.canvas.rect = { left: 10, top: 20, width: 1024, height: 768 };
  win.devicePixelRatio = 2;
  app.canvas.observer.resize();
  win.emit('keyup', { key: 'x' });
  app.canvas.rect = { left: 10, top: 20, width: 1280, height: 720 };
  win.devicePixelRatio = 2.5;
  app.canvas.observer.resize();

  flush();
  assert.deepEqual(app.batches[1], [
    { tag: 'EvPointerMove', value: { x: 45, y: 75 } },
    { tag: 'EvKeyDown', value: { codepoint: 120, key_code: 88, mods: 0 } },
    { tag: 'EvPointerMove', value: { x: 60, y: 90 } },
    { tag: 'EvWheel', value: { x: 25, y: 25, dx: -3, dy: -25, mods: 0 } },
    { tag: 'EvWheel', value: { x: 32, y: 32, dx: -1, dy: -10, mods: 2 } },
    { tag: 'EvResize', value: { width: 1024, height: 768, scale: 2 } },
    { tag: 'EvKeyUp', value: { key_code: 88, mods: 0 } },
    { tag: 'EvResize', value: { width: 1280, height: 720, scale: 2.5 } },
  ]);
  app.dispose();
});

test('navigation keys prevent browser scrolling while printable ASCII 35..40 stay single-inserted', async () => {
  const { win, imeInput, flush, mount } = page();
  const app = await mount();
  flush();

  for (const key of ['PageUp', 'PageDown', 'End', 'Home', 'ArrowLeft', 'ArrowUp', 'ArrowRight', 'ArrowDown']) {
    assert.equal(win.emit('keydown', { key }), true, `${key} must call preventDefault`);
  }
  for (const key of ['#', '$', '%', '&', "'", '(']) {
    assert.equal(win.emit('keydown', { key }), false, `${key} must not call preventDefault`);
    imeInput.emit('beforeinput', { inputType: 'insertText', data: key });
    imeInput.emit('input', { inputType: 'insertText', data: key });
    win.emit('keyup', { key });
  }
  flush();

  const batch = app.batches[1];
  const commits = batch.filter((ev) => ev.tag === 'EvImeCommit');
  assert.deepEqual(commits, []);
  const downs = batch.filter((ev) => ev.tag === 'EvKeyDown').map((ev) => [ev.value.codepoint, ev.value.key_code]);
  assert.deepEqual(downs, [
    [0, 0x121], [0, 0x122], [0, 0x123], [0, 0x124], [0, 0x125], [0, 0x126], [0, 0x127], [0, 0x128],
    [35, 35], [36, 36], [37, 37], [38, 38], [39, 39], [40, 40],
  ]);
  app.dispose();
});

test('another text box on the page keeps its keys, clipboard and focus', async () => {
  const { win, imeInput, flush, mount, pending } = page();
  const app = await mount();
  flush();
  const other = new Element();
  const from = (el) => ({ composedPath: () => [el] });
  const clipboardData = { getData: () => 'pasted', setData() {} };
  const act = (el) => [
    win.emit('keydown', { key: 'Backspace', ...from(el) }),
    win.emit('copy', { clipboardData, ...from(el) }),
    win.emit('cut', { clipboardData, ...from(el) }),
    win.emit('paste', { clipboardData, ...from(el) }),
  ];
  const seen = app.batches.length;
  app.output.clipboard_write = { tag: 'Some', value: 'app selection' };
  assert.deepEqual(act(other), [false, false, false, false]);
  assert.equal(pending.size, 0);
  assert.equal(app.batches.length, seen);
  assert.deepEqual(act(app.canvas), [true, true, true, true]);
  flush();

  // An app text field takes the focus from the canvas, never from the other box.
  let focuses = 0;
  imeInput.focus = () => { focuses++; };
  Object.assign(app.output, { ime_active: true, ime_x: 0, ime_y: 0 });
  for (const [el, want] of [[other, 0], [app.canvas, 1]]) {
    document.activeElement = el;
    win.emit('keydown', { key: 'a', ...from(app.canvas) });
    flush();
    assert.equal(focuses, want);
  }
  app.dispose();
});

test('cancelled IME composition emits an empty commit and soft keyboard edits map without duplicating hardware keys', async () => {
  const { win, imeInput, flush, mount } = page();
  const app = await mount();
  flush();

  // Cancelled composition clears preedit.
  imeInput.emit('compositionstart');
  imeInput.emit('compositionupdate', { data: 'にほん' });
  imeInput.emit('compositionend', { data: '' });

  // Soft keyboard after keyCode 229: delete, word delete, newline, and autocorrect (data & dataTransfer).
  win.emit('keydown', { key: 'Unidentified', keyCode: 229 });
  assert.equal(imeInput.emit('beforeinput', { inputType: 'deleteContentBackward' }), true);
  imeInput.emit('input', { inputType: 'deleteContentBackward' });
  assert.equal(imeInput.emit('beforeinput', { inputType: 'deleteContentForward' }), true);
  assert.equal(imeInput.emit('beforeinput', { inputType: 'deleteWordBackward' }), true);
  assert.equal(imeInput.emit('beforeinput', { inputType: 'deleteWordForward' }), true);
  assert.equal(imeInput.emit('beforeinput', { inputType: 'insertLineBreak' }), true);
  imeInput.emit('input', { inputType: 'insertLineBreak' });
  imeInput.emit('input', { inputType: 'insertParagraph' });
  assert.equal(imeInput.emit('beforeinput', { inputType: 'insertReplacementText', data: 'herbs' }), true);
  imeInput.emit('input', { inputType: 'insertReplacementText', data: 'herbs' });
  assert.equal(imeInput.emit('beforeinput', {
    inputType: 'insertReplacementText',
    data: null,
    dataTransfer: { getData: (t) => (t === 'text/plain' ? 'flowers' : '') },
  }), true);

  // Hardware Enter and printable key do not double-insert through input.
  assert.equal(win.emit('keydown', { key: 'Enter' }), true);
  win.emit('keyup', { key: 'Enter' });
  assert.equal(win.emit('keydown', { key: 'k' }), false);
  assert.equal(imeInput.emit('beforeinput', { inputType: 'insertText', data: 'k' }), false);
  imeInput.emit('input', { inputType: 'insertText', data: 'k' });
  win.emit('keyup', { key: 'k' });

  flush();
  assert.deepEqual(app.batches[1], [
    { tag: 'EvImePreedit', value: { text: 'にほん', cursor_start: 9, cursor_end: 9 } },
    { tag: 'EvImeCommit', value: { text: '' } },
    { tag: 'EvKeyDown', value: { codepoint: 0, key_code: 8, mods: 0 } },
    { tag: 'EvKeyUp', value: { key_code: 8, mods: 0 } },
    { tag: 'EvKeyDown', value: { codepoint: 0, key_code: 127, mods: 0 } },
    { tag: 'EvKeyUp', value: { key_code: 127, mods: 0 } },
    { tag: 'EvKeyDown', value: { codepoint: 0, key_code: 8, mods: 4 } },
    { tag: 'EvKeyUp', value: { key_code: 8, mods: 4 } },
    { tag: 'EvKeyDown', value: { codepoint: 0, key_code: 127, mods: 4 } },
    { tag: 'EvKeyUp', value: { key_code: 127, mods: 4 } },
    { tag: 'EvKeyDown', value: { codepoint: 13, key_code: 13, mods: 0 } },
    { tag: 'EvKeyUp', value: { key_code: 13, mods: 0 } },
    { tag: 'EvKeyDown', value: { codepoint: 13, key_code: 13, mods: 0 } },
    { tag: 'EvKeyUp', value: { key_code: 13, mods: 0 } },
    { tag: 'EvImeCommit', value: { text: 'herbs' } },
    { tag: 'EvImeCommit', value: { text: 'flowers' } },
    { tag: 'EvKeyDown', value: { codepoint: 13, key_code: 13, mods: 0 } },
    { tag: 'EvKeyUp', value: { key_code: 13, mods: 0 } },
    { tag: 'EvKeyDown', value: { codepoint: 107, key_code: 75, mods: 0 } },
    { tag: 'EvKeyUp', value: { key_code: 75, mods: 0 } },
  ]);
  app.dispose();
});

test('beforeunload and persisted pagehide keep the app live, while unpersisted pagehide disposes', async () => {
  const { win, pending, flush, mount } = page();
  const app = await mount();
  flush();

  win.emit('beforeunload');
  win.emit('pagehide', { persisted: true });
  assert.equal(app.machine.closes, 0);

  // Returning from bfcache schedules a repaint and keeps input active.
  win.emit('pageshow', { persisted: true });
  assert.equal(pending.size, 1);
  win.emit('keydown', { key: 'z' });
  flush();
  assert.deepEqual(app.batches[1], [
    { tag: 'EvKeyDown', value: { codepoint: 122, key_code: 90, mods: 0 } },
  ]);

  win.emit('pagehide', { persisted: false });
  assert.equal(app.machine.closes, 1);
});

test('display DPR changes update canvas scale and EvResize without ResizeObserver firing', async () => {
  const { win, mediaQueries, flush, mount } = page();
  win.devicePixelRatio = 1;
  const app = await mount();
  flush();
  assert.deepEqual([app.canvas.width, app.canvas.height], [640, 480]);

  win.devicePixelRatio = 2;
  mediaQueries.get('(resolution: 1dppx)').emit('change');
  assert.deepEqual([app.canvas.width, app.canvas.height], [1280, 960]);
  flush();
  assert.deepEqual(app.batches[1], [
    { tag: 'EvResize', value: { width: 640, height: 480, scale: 2 } },
  ]);

  // Self-renewed listener tracks subsequent monitor moves too.
  win.devicePixelRatio = 1.5;
  mediaQueries.get('(resolution: 2dppx)').emit('change');
  assert.deepEqual([app.canvas.width, app.canvas.height], [960, 720]);
  flush();
  assert.deepEqual(app.batches[2], [
    { tag: 'EvResize', value: { width: 640, height: 480, scale: 1.5 } },
  ]);
  app.dispose();
});

test('clipboard writes run synchronously inside user gestures and surface failures through onStatus', async () => {
  const { win, pending, flush, mount } = page();
  const statuses = [];
  const written = [];
  const origDescriptor = Object.getOwnPropertyDescriptor(globalThis, 'navigator');
  let nextWrite = (text) => { written.push(text); return Promise.resolve(); };
  Object.defineProperty(globalThis, 'navigator', {
    configurable: true,
    value: { clipboard: { writeText: (text) => nextWrite(text) } },
  });
  try {
    const app = await mount({ onStatus: (s) => statuses.push(s) });
    flush();

    // Ctrl+C flushes synchronously before any rAF tick.
    app.output.clipboard_write = { tag: 'Some', value: 'selected text' };
    win.emit('keydown', { key: 'c', ctrlKey: true });
    assert.deepEqual(written, ['selected text']);
    assert.equal(pending.size, 0);

    // Clicking a copy button on the canvas flushes pointerup synchronously inside click.
    app.output.clipboard_write = { tag: 'Some', value: 'button copy' };
    app.canvas.emit('pointerdown', { pointerId: 1, button: 0, clientX: 20, clientY: 30 });
    app.canvas.emit('pointerup', { pointerId: 1, button: 0, clientX: 20, clientY: 30 });
    assert.equal(written.length, 1);
    app.canvas.emit('click');
    assert.deepEqual(written, ['selected text', 'button copy']);

    // Browser copy event writes straight to clipboardData without requiring navigator.clipboard.
    app.output.clipboard_write = { tag: 'Some', value: 'menu copy' };
    const copied = {};
    const prevented = win.emit('copy', {
      clipboardData: { setData: (mime, text) => { copied[mime] = text; } },
    });
    assert.equal(prevented, true);
    assert.equal(copied['text/plain'], 'menu copy');

    // Rejected writeText surfaces through onStatus instead of being swallowed.
    app.output.clipboard_write = { tag: 'Some', value: 'denied text' };
    nextWrite = () => Promise.reject(new Error('NotAllowedError'));
    win.emit('keydown', { key: 'c', ctrlKey: true });
    await new Promise((resolve) => setImmediate(resolve));
    assert.match(statuses.at(-1), /Clipboard copy failed: NotAllowedError/);

    // Missing Clipboard API also surfaces through onStatus.
    Object.defineProperty(globalThis, 'navigator', { configurable: true, value: {} });
    app.output.clipboard_write = { tag: 'Some', value: 'no api' };
    win.emit('keydown', { key: 'x', ctrlKey: true });
    assert.match(statuses.at(-1), /Clipboard copy failed: Clipboard API is unavailable/);
    app.dispose();
  } finally {
    if (origDescriptor) Object.defineProperty(globalThis, 'navigator', origDescriptor);
  }
});
