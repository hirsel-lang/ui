// Reusable browser host shell for Hirsel UI WASM (Compute ABI v2) apps.
// Connects a Hirsel WASM machine to WebGPU (with WebGL2 fallback), DOM input/IME/clipboard,
// ResizeObserver HiDPI scaling, on-demand requestAnimationFrame, the accessibility DOM mirror (a11y_dom.js)
// and system notifications (notify.js).

import { createWebGpuRenderer } from './renderer_webgpu.js';
import { createWebGl2Renderer } from './renderer_webgl2.js';
import { createPresenter } from './presenter.js';
import { clearA11yDom, syncA11yDom } from './a11y_dom.js';
import { createNotifier } from './notify.js';
import { createFrameTrace } from './frame_trace.js';
import { unwrapOutcome as unwrap, wireLimit } from './outcome.js';

const LIMITS = { bytes: 60_000_000n, steps: 2_000_000_000n };
const FONT_CHUNK_BYTES = 262_144;
const CURSORS = [
    'default', 'pointer', 'text', 'col-resize', 'row-resize', 'grab',
    'grabbing', 'crosshair', 'not-allowed', 'copy', 'alias', 'context-menu',
    'default', 'vertical-text', 'w-resize', 'e-resize', 'n-resize', 's-resize',
    'zoom-in', 'zoom-out', 'none',
];

function mapMods(e) {
  let m = 0;
  if (e.shiftKey) m |= 1;
  if (e.ctrlKey) m |= 2;
  if (e.altKey) m |= 4;
  if (e.metaKey) m |= 8;
  return m;
}

function mapKey(e) {
  const mods = mapMods(e);
  switch (e.key) {
    case 'Backspace': return { cp: 0, kc: 8, mods };
    case 'Tab':       return { cp: 0, kc: 9, mods };
    case 'Enter':     return { cp: 13, kc: 13, mods };
    case 'Escape':    return { cp: 0, kc: 27, mods };
    // ui_core.root navigation key codes sit above the printable ASCII range.
    case 'PageUp':    return { cp: 0, kc: 0x121, mods };
    case 'PageDown':  return { cp: 0, kc: 0x122, mods };
    case 'End':       return { cp: 0, kc: 0x123, mods };
    case 'Home':      return { cp: 0, kc: 0x124, mods };
    case 'ArrowLeft': return { cp: 0, kc: 0x125, mods };
    case 'ArrowUp':   return { cp: 0, kc: 0x126, mods };
    case 'ArrowRight':return { cp: 0, kc: 0x127, mods };
    case 'ArrowDown': return { cp: 0, kc: 0x128, mods };
    case 'Delete':    return { cp: 0, kc: 127, mods };
    default: break;
  }
  // One character, which is two UTF-16 units outside the basic plane; named keys ("Dead",
  // "Shift", "F1") are longer.
  if ([...e.key].length === 1) {
    const cp = e.key.codePointAt(0) >>> 0;
    const upper = e.key.toUpperCase();
    const ucp = upper.codePointAt(0) >>> 0;
    const kc = (ucp >= 65 && ucp <= 90) ? ucp : (cp === 32 ? 32 : cp);
    const hasCmd = (mods & (2 | 4 | 8)) !== 0;
    return { cp: hasCmd ? 0 : cp, kc, mods };
  }
  return null;
}

function mapButton(domBtn) {
  if (domBtn === 0) return 0;
  if (domBtn === 2) return 1; // Hirsel SigRightClick triggers on button == 1
  return 2;
}

export async function mountHirselApp(options) {
  const controller = new AbortController();
  const lifetime = {
    signal: controller.signal,
    dispose() {
      if (controller.signal.aborted) return;
      controller.abort();
      lifetime.cleanup?.();
    },
  };
  try {
    return await start(options, lifetime);
  } catch (error) {
    lifetime.dispose();
    throw error;
  }
}

async function start({
  canvas,
  a11yRoot,
  imeInput,
  sdkModule,
  wasmDigest,
  wasmUrl,
  shaderBaseUrl,
  fonts = [],
  // Called with the machine's exports right after it opens, before any font is handed over:
  // the place for a page to pass on what its URL asks for. Returns a call outcome.
  setup = null,
  onStatus = () => {},
  // Called after each step with the machine's exports, for a page that carries something else
  // for the app, such as messages for a server.
  afterStep = () => {},
  // Opens the interaction lab's recorder. Called when the user asks for the last five seconds
  // (Ctrl+Alt+Shift+T) or for the last hitch (Ctrl+Alt+Shift+H) with the machine's exports, the
  // capture, which is empty without a frame to show, and whether it is a hitch.
  onCapture = null,
  // The letters of the Ctrl/Cmd shortcuts the app wants and the browser has a use for, such as
  // ['f'] for an app with its own find.
  keys = [],
}, lifetime) {
  const { signal, dispose } = lifetime;
  onStatus('Initializing GPU renderer...');
  const params = new URLSearchParams(window.location.search);
  const forceGl = params.get('renderer') === 'webgl2';

  const presenter = await createPresenter({
    canvas, signal,
    webGpu: forceGl ? null : () => createWebGpuRenderer(canvas, shaderBaseUrl, signal),
    webGl2: createWebGl2Renderer,
    size: () => [canvas.width, canvas.height],
    onRestored: reportFrame,
  });
  canvas = presenter.canvas;

  onStatus(`Loading WASM (${presenter.backend})...`);
  const response = await fetch(wasmUrl);
  // The loader refuses bytes that are not the module it was made with, so it goes first.
  const binding = await sdkModule.load(response.clone(), { digest: wasmDigest });
  const limit = wireLimit(new Uint8Array(await response.arrayBuffer()));
  const unwrapOutcome = (label, out) => unwrap(label, out, limit);

  function readSize() {
    const rect = canvas.getBoundingClientRect();
    const dpr = Math.max(1, Math.min(window.devicePixelRatio || 1, 3));
    const cssW = Math.max(320, Math.round(rect.width || window.innerWidth));
    const cssH = Math.max(240, Math.round(rect.height || window.innerHeight));
    const physW = Math.max(1, Math.round(cssW * dpr));
    const physH = Math.max(1, Math.round(cssH * dpr));
    if (canvas.width !== physW || canvas.height !== physH) {
      canvas.width = physW;
      canvas.height = physH;
    }
    return { cssW, cssH, dpr };
  }

  let dims = readSize();
  const open = binding.open.modules.web.entries;
  const machine = unwrapOutcome('open', open.open(dims.cssW, dims.cssH, dims.dpr, LIMITS));
  let rafId = null;
  let ro;
  let notifier;
  const captured = new Set();
  lifetime.cleanup = () => {
    try {
      if (rafId !== null) cancelAnimationFrame(rafId);
      ro?.disconnect();
      for (const id of captured) release(id);
      clearA11yDom(a11yRoot, [canvas, imeInput]);
      notifier?.dispose();
    } finally {
      if (!machine.retired) machine.close();
    }
  };
  const web = machine.step.modules.web.entries;
  if (setup) unwrapOutcome('setup', setup(web, LIMITS));

  if (!fonts.length && typeof web.commit_font === 'function') {
    throw new Error('No UI font supplied. Provide the regular TTF URL in fonts[0].');
  }
  for (let slot = 0; slot < fonts.length; slot++) {
    onStatus(`Loading font ${slot + 1}/${fonts.length}...`);
    const resp = await fetch(fonts[slot]);
    if (!resp.ok) {
      throw new Error(`Could not load font ${fonts[slot]} (HTTP ${resp.status})`);
    }
    const buf = new Uint8Array(await resp.arrayBuffer());
    for (let off = 0; off < buf.length; off += FONT_CHUNK_BYTES) {
      unwrapOutcome('stage_font_chunk', web.stage_font_chunk(buf.subarray(off, off + FONT_CHUNK_BYTES), LIMITS));
    }
    const id = unwrapOutcome('commit_font', web.commit_font(slot, LIMITS));
    if (id === 0) throw new Error(`Could not register font ${fonts[slot]}. Supply a supported TTF file.`);
  }

  const devShaders = params.get('shaders') === 'dev';
  const trace = onCapture || devShaders ? createFrameTrace({
    onShader: devShaders ? event => console.info('WebGPU shader submitted', event) : null,
  }) : null;
  const queue = [{ tag: 'EvWireLimit', value: { bytes: limit } }];
  let ticking = false;
  let consecutive = false;
  let wantsFrames = true;
  let lastStepMs = 0;
  let activeClipboardEvent = null;
  let clipboardNotice = null;
  let clipboardNoticeUntil = 0;

  // The page may hold more than the app. Keys, clipboard actions and focus that belong to
  // another element of it stay there; with nothing else focused they are the app's.
  function elsewhere(el) {
    return Boolean(el) && el !== window && el !== document && el !== document.body &&
      el !== canvas && el !== imeInput && !el.contains?.(canvas) && !a11yRoot?.contains?.(el);
  }
  function focusedElement() {
    let el = document.activeElement;
    while (el?.shadowRoot?.activeElement) el = el.shadowRoot.activeElement;
    return el;
  }

  function reportFrame(nowMs = performance.now()) {
    if (clipboardNotice && nowMs < clipboardNoticeUntil) {
      onStatus(clipboardNotice);
      return;
    }
    clipboardNotice = null;
    const heldMb = (Number(machine.held) / (1024 * 1024)).toFixed(1);
    onStatus(`${presenter.backend} | ${presenter.scene.count} quads | ${lastStepMs.toFixed(1)} ms | ${heldMb} MB WASM`);
  }

  function schedule() {
    if (rafId === null && !signal.aborted) {
      consecutive = ticking;
      rafId = requestAnimationFrame(tick);
    }
  }

  function flushNow(nowMs) {
    if (signal.aborted || ticking) return;
    if (rafId !== null) {
      cancelAnimationFrame(rafId);
      rafId = null;
    }
    consecutive = false;
    tick(nowMs || performance.now());
  }

  function reportClipboardError(error, nowMs) {
    if (signal.aborted) return;
    const detail = error && error.message ? error.message : String(error);
    clipboardNotice = `Clipboard copy failed: ${detail}`;
    clipboardNoticeUntil = (nowMs || performance.now()) + 4000;
    onStatus(clipboardNotice);
  }

  function writeClipboard(text, nowMs) {
    if (activeClipboardEvent?.clipboardData) {
      try {
        activeClipboardEvent.clipboardData.setData('text/plain', text);
        activeClipboardEvent.preventDefault();
        clipboardNotice = null;
        return;
      } catch {
        // Fall through to async Clipboard API if clipboardData is restricted.
      }
    }
    const api = globalThis.navigator?.clipboard;
    if (!api || typeof api.writeText !== 'function') {
      reportClipboardError(new Error('Clipboard API is unavailable'), nowMs);
      return;
    }
    try {
      const result = api.writeText(text);
      clipboardNotice = null;
      Promise.resolve(result).then(
        () => { clipboardNotice = null; },
        (error) => reportClipboardError(error, performance.now()),
      );
    } catch (error) {
      reportClipboardError(error, nowMs);
    }
  }

  async function reloadShaders(event, signal, selected) {
    if (selected !== undefined && typeof selected !== 'function') throw TypeError('Expected a selection callback');
    const report = selected && (active => queueMicrotask(() => selected(active)));
    const edit = await presenter.reloadShaders(event, signal, report);
    schedule();
    return edit;
  }

  // `when` is the time of the DOM event that `ev` came from.
  function pushEvent(ev, when = 0) {
    if (signal.aborted) return;
    trace?.input(ev.tag, when);
    const len = queue.length;
    if (len > 0) {
      const prev = queue[len - 1];
      if (ev.tag === 'EvPointerMove' && prev.tag === 'EvPointerMove') {
        prev.value.x = ev.value.x;
        prev.value.y = ev.value.y;
        schedule();
        return;
      }
      if (ev.tag === 'EvWheel' && prev.tag === 'EvWheel' && prev.value.mods === ev.value.mods) {
        prev.value.x = ev.value.x;
        prev.value.y = ev.value.y;
        prev.value.dx += ev.value.dx;
        prev.value.dy += ev.value.dy;
        schedule();
        return;
      }
      if (ev.tag === 'EvResize' && prev.tag === 'EvResize') {
        prev.value.width = ev.value.width;
        prev.value.height = ev.value.height;
        prev.value.scale = ev.value.scale;
        schedule();
        return;
      }
    }
    queue.push(ev);
    schedule();
  }

  notifier = createNotifier({
    api: window.Notification,
    pushEvent,
    focus: () => window.focus(),
  });

  function tick(nowMs) {
    if (signal.aborted) return;
    ticking = true;
    try {
      turn(nowMs);
    } finally {
      ticking = false;
    }
  }

  function turn(nowMs) {
    rafId = null;
    trace?.begin(nowMs, consecutive);
    const batch = queue.splice(0, queue.length);
    const t0 = performance.now();
    let frame;
    try {
      frame = unwrapOutcome('step', web.step(batch, nowMs, LIMITS));
    } catch (error) {
      // A retired machine took the app's state with it, so no later step can work.
      if (machine.retired) {
        dispose();
        onStatus(`Stopped: ${error.message}`);
      }
      throw error;
    }
    lastStepMs = performance.now() - t0;
    if (frame.drawing_warning?.tag === 'Some') {
      console.warn(frame.drawing_warning.value);
    }
    if (frame.rendered) {
      trace?.painted(
        frame.work,
        frame.instances_le.byteLength + frame.outlines_le.byteLength + frame.images_le.byteLength,
        Number(machine.held),
      );
    }
    presenter.present(frame, trace);
    afterStep(web);
    if (signal.aborted) return;
    if (imeInput) {
      if (frame.ime_active) {
        imeInput.style.left = `${frame.ime_x}px`;
        imeInput.style.top = `${frame.ime_y}px`;
        const focused = focusedElement();
        if (focused !== imeInput && !elsewhere(focused)) {
          imeInput.focus({ preventScroll: true });
        }
      } else if (focusedElement() === imeInput) {
        if (typeof canvas.focus === 'function') canvas.focus({ preventScroll: true });
        else imeInput.blur();
      }
    }
    syncA11yDom(a11yRoot, frame, (node, action = 0, value) => {
      pushEvent({
        tag: value === undefined ? 'EvAccessible' : 'EvSetValue',
        value: {
          node: node.id,
          incarnation: node.incarnation,
          revision_low: node.revision[0],
          revision_high: node.revision[1],
          ...(value === undefined ? { action } : { value }),
        },
      });
    }, [canvas, imeInput]);

    canvas.style.cursor = CURSORS[frame.cursor] || 'default';
    if (frame.title && document.title !== frame.title) {
      document.title = frame.title;
    }
    if (frame.clipboard_write && frame.clipboard_write.tag === 'Some') {
      writeClipboard(frame.clipboard_write.value, nowMs);
    }
    notifier.apply(frame);
    if (signal.aborted) return;

    wantsFrames = frame.wants_frames;
    reportFrame(nowMs);

    if (wantsFrames || queue.length > 0) {
      schedule();
    }
  }

  function canvasCoords(e) {
    const r = canvas.getBoundingClientRect();
    return [e.clientX - r.left, e.clientY - r.top];
  }

  let inside = false;
  function release(id) {
    captured.delete(id);
    if (canvas.hasPointerCapture(id)) canvas.releasePointerCapture(id);
  }

  function leave(e) {
    if (!inside) return;
    inside = false;
    pushEvent({ tag: 'EvPointerLeave' }, e.timeStamp);
  }

  function contact(e, phase) {
    if (e.pointerType !== 'touch' && e.pointerType !== 'pen') return false;
    const [x, y] = canvasCoords(e);
    pushEvent({ tag: 'EvContact', value: {
      id: BigInt(e.pointerId), kind: { tag: e.pointerType === 'touch' ? 'Touch' : 'Pen' },
      x, y, pressure: e.pressure, phase: { tag: phase }, mods: mapMods(e),
    } }, e.timeStamp);
    return true;
  }

  function cancel(e) {
    if (!captured.has(e.pointerId)) return;
    release(e.pointerId);
    if (contact(e, 'Cancelled')) { inside = false; return; }
    leave(e);
  }

  canvas.addEventListener('pointermove', (e) => {
    if (!captured.has(e.pointerId) && (captured.size || e.isPrimary === false)) return;
    inside = true;
    if (contact(e, 'Moved')) return;
    const [x, y] = canvasCoords(e);
    // The browser merges the moves of a frame into one event, which has the time of the last.
    for (const merged of trace ? (e.getCoalescedEvents?.() ?? []).slice(0, -1) : []) {
      trace.input('EvPointerMove', merged.timeStamp);
    }
    pushEvent({ tag: 'EvPointerMove', value: { x, y } }, e.timeStamp);
  }, { signal });

  canvas.addEventListener('pointerdown', (e) => {
    if (captured.has(e.pointerId) || (captured.size && e.pointerType !== 'touch')) return;
    canvas.setPointerCapture(e.pointerId);
    captured.add(e.pointerId);
    inside = true;
    if (contact(e, 'Began')) return;
    const [x, y] = canvasCoords(e);
    pushEvent({
      tag: 'EvPointerDown',
      value: { x, y, button: mapButton(e.button), mods: mapMods(e), clicks: Math.max(1, e.detail | 0) },
    }, e.timeStamp);
  }, { signal });

  canvas.addEventListener('pointerup', (e) => {
    if (!captured.has(e.pointerId)) return;
    release(e.pointerId);
    if (contact(e, 'Ended')) { inside = false; return; }
    const [x, y] = canvasCoords(e);
    pushEvent({
      tag: 'EvPointerUp',
      value: { x, y, button: mapButton(e.button), mods: mapMods(e) },
    }, e.timeStamp);
  }, { signal });

  canvas.addEventListener('pointercancel', cancel, { signal });
  canvas.addEventListener('lostpointercapture', cancel, { signal });
  canvas.addEventListener('pointerleave', (e) => {
    if (!captured.has(e.pointerId) && (captured.size || e.isPrimary === false)) return;
    if (captured.has(e.pointerId)) cancel(e);
    else leave(e);
  }, { signal });

  canvas.addEventListener('contextmenu', (e) => {
    e.preventDefault();
  }, { signal });

  canvas.addEventListener('click', (e) => {
    if (queue.length > 0) flushNow(e.timeStamp || performance.now());
  }, { signal });

  canvas.addEventListener('wheel', (e) => {
    e.preventDefault();
    const [x, y] = canvasCoords(e);
    const scale = e.deltaMode === 1 ? 24 : (e.deltaMode === 2 ? dims.cssH : 1);
    // ui_core moves content by the delta (positive dy shows what is above), the opposite of a DOM wheel delta.
    // A trackpad pinch arrives as a wheel with ctrlKey set.
    pushEvent({
      tag: 'EvWheel',
      value: { x, y, dx: -e.deltaX * scale, dy: -e.deltaY * scale, mods: mapMods(e) },
    }, e.timeStamp);
  }, { passive: false, signal });

  let composing = false;
  // The key held down types its character itself; the text field hears of it too.
  let keyTypes = false;
  let beforeInputHandled = false;
  if (imeInput) {
    const utf8 = new TextEncoder();
    const pushSoftKey = (cp, kc, mods, when) => {
      pushEvent({ tag: 'EvKeyDown', value: { codepoint: cp, key_code: kc, mods } }, when);
      pushEvent({ tag: 'EvKeyUp', value: { key_code: kc, mods } }, when);
    };
    const applyInputEdit = (e) => {
      const text = e.data ?? e.dataTransfer?.getData?.('text/plain') ?? '';
      switch (e.inputType) {
        case 'insertText':
        case 'insertReplacementText':
          if (!text) return false;
          pushEvent({ tag: 'EvImeCommit', value: { text } }, e.timeStamp);
          return true;
        case 'insertLineBreak':
        case 'insertParagraph':
          pushSoftKey(13, 13, 0, e.timeStamp);
          return true;
        case 'deleteContentBackward':
          pushSoftKey(0, 8, 0, e.timeStamp);
          return true;
        case 'deleteContentForward':
          pushSoftKey(0, 127, 0, e.timeStamp);
          return true;
        case 'deleteWordBackward':
          pushSoftKey(0, 8, 4, e.timeStamp);
          return true;
        case 'deleteWordForward':
          pushSoftKey(0, 127, 4, e.timeStamp);
          return true;
        default:
          return false;
      }
    };
    imeInput.addEventListener('compositionstart', () => {
      composing = true;
      beforeInputHandled = false;
    }, { signal });
    imeInput.addEventListener('compositionupdate', (e) => {
      const txt = e.data || '';
      const end = utf8.encode(txt).length;
      pushEvent({ tag: 'EvImePreedit', value: { text: txt, cursor_start: end, cursor_end: end } }, e.timeStamp);
    }, { signal });
    imeInput.addEventListener('compositionend', (e) => {
      composing = false;
      beforeInputHandled = false;
      const txt = e.data || '';
      imeInput.value = '';
      pushEvent({ tag: 'EvImeCommit', value: { text: txt } }, e.timeStamp);
    }, { signal });
    // Text or edits no hardware key typed: soft keyboards, emoji picker, dictation, autocorrect.
    imeInput.addEventListener('beforeinput', (e) => {
      beforeInputHandled = false;
      if (composing || e.isComposing || keyTypes) return;
      if (applyInputEdit(e)) {
        beforeInputHandled = true;
        e.preventDefault();
      }
    }, { signal });
    imeInput.addEventListener('input', (e) => {
      const handled = beforeInputHandled;
      beforeInputHandled = false;
      if (composing || e.isComposing) return;
      if (!handled && !keyTypes) {
        applyInputEdit(e);
      }
      keyTypes = false;
      imeInput.value = '';
    }, { signal });
  }

  const taken = new Set(['a', 'c', 'x', 'y', 'z', ...keys]);
  window.addEventListener('keydown', (e) => {
    // Key code 229 is a key the input method took: Safari sends the one that ends a
    // composition after compositionend, with isComposing already false.
    if (composing || e.isComposing || e.keyCode === 229) {
      if (e.keyCode === 229) keyTypes = false;
      return;
    }
    if (devShaders && e.ctrlKey && e.altKey && e.shiftKey && !e.metaKey && e.code === 'KeyP') {
      e.preventDefault();
      if (!e.repeat) reloadShaders().catch(error => {
        if (error.name !== 'AbortError') console.error(error);
      });
      return;
    }
    if (onCapture && e.ctrlKey && e.altKey && e.shiftKey && !e.metaKey && (e.code === 'KeyT' || e.code === 'KeyH')) {
      e.preventDefault();
      if (e.repeat) return;
      const hitch = e.code === 'KeyH';
      onCapture(web, hitch ? trace.hitch() : trace.capture(), hitch, trace.shaders);
      schedule();
      return;
    }
    if (elsewhere(e.composedPath()[0])) return;
    const cmd = e.ctrlKey || e.metaKey;
    const keyLower = e.key.toLowerCase();
    // Allow browser native paste event to fire so we receive clipboard text cleanly.
    if (cmd && keyLower === 'v') return;
    const mapped = mapKey(e);
    if (!mapped) return;
    // What a page would scroll, move the focus or edit with is the app's.
    if (
      mapped.kc === 8 || mapped.kc === 9 || mapped.kc === 13 || mapped.kc === 27 || mapped.kc === 32 ||
      (mapped.kc >= 0x121 && mapped.kc <= 0x128) || mapped.kc === 127 ||
      (cmd && taken.has(keyLower))
    ) {
      e.preventDefault();
    }
    keyTypes = !e.defaultPrevented;
    pushEvent({
      tag: 'EvKeyDown',
      value: { codepoint: mapped.cp, key_code: mapped.kc, mods: mapped.mods },
    }, e.timeStamp);
    if (cmd && !e.altKey && (keyLower === 'c' || keyLower === 'x')) {
      flushNow(e.timeStamp || performance.now());
    }
  }, { signal });

  window.addEventListener('keyup', (e) => {
    keyTypes = false;
    beforeInputHandled = false;
    const mapped = mapKey(e);
    if (!mapped) return;
    pushEvent({
      tag: 'EvKeyUp',
      value: { key_code: mapped.kc, mods: mapped.mods },
    });
  }, { signal });

  function handleClipboardAction(e, keyCode) {
    if (signal.aborted || elsewhere(e.composedPath()[0])) return;
    activeClipboardEvent = e;
    try {
      pushEvent({ tag: 'EvKeyDown', value: { codepoint: 0, key_code: keyCode, mods: 2 } }, e.timeStamp);
      pushEvent({ tag: 'EvKeyUp', value: { key_code: keyCode, mods: 2 } }, e.timeStamp);
      flushNow(e.timeStamp || performance.now());
    } finally {
      activeClipboardEvent = null;
    }
  }
  window.addEventListener('copy', (e) => handleClipboardAction(e, 67), { signal });
  window.addEventListener('cut', (e) => handleClipboardAction(e, 88), { signal });

  window.addEventListener('paste', (e) => {
    if (elsewhere(e.composedPath()[0])) return;
    const text = e.clipboardData ? e.clipboardData.getData('text/plain') : '';
    if (text) {
      e.preventDefault();
      pushEvent({ tag: 'EvPaste', value: { text } }, e.timeStamp);
    }
  }, { signal });

  let textScale = 1;
  function reportTextScale() {
    const next = Number.parseFloat(window.getComputedStyle?.(document.documentElement).fontSize) / 16;
    if (Number.isFinite(next) && next > 0 && next !== textScale) {
      textScale = next;
      pushEvent({ tag: 'EvTextScale', value: { scale: next } });
    }
  }
  let dprController = null;
  let dprMedia = null;
  function watchDpr() {
    dprController?.abort();
    dprController = null;
    dprMedia = null;
    if (signal.aborted || typeof window.matchMedia !== 'function') return;
    const raw = window.devicePixelRatio || 1;
    const mq = window.matchMedia(`(resolution: ${raw}dppx)`);
    if (!mq || typeof mq.addEventListener !== 'function') return;
    dprMedia = mq;
    dprController = new AbortController();
    mq.addEventListener('change', () => {
      if (signal.aborted) return;
      watchDpr();
      syncMetrics();
    }, { once: true, signal: dprController.signal });
  }
  function syncMetrics() {
    if (signal.aborted) return;
    reportTextScale();
    const next = readSize();
    if (next.cssW !== dims.cssW || next.cssH !== dims.cssH || next.dpr !== dims.dpr) {
      const dprChanged = next.dpr !== dims.dpr;
      dims = next;
      if (dprChanged) watchDpr();
      pushEvent({ tag: 'EvResize', value: { width: dims.cssW, height: dims.cssH, scale: dims.dpr } });
    }
  }
  reportTextScale();
  ro = new ResizeObserver(syncMetrics);
  try {
    ro.observe(canvas, { box: 'device-pixel-content-box' });
  } catch {
    ro.observe(canvas);
  }
  signal.addEventListener('abort', () => {
    dprController?.abort();
    dprController = null;
    dprMedia = null;
  }, { once: true });
  watchDpr();

  const calm = window.matchMedia('(prefers-reduced-motion: reduce)');
  const reportMotion = () => pushEvent({ tag: 'EvReduceMotion', value: { on: Boolean(calm.matches) } });
  calm.addEventListener('change', reportMotion, { signal });
  reportMotion();

  window.addEventListener('pagehide', (e) => {
    if (!e.persisted) dispose();
  }, { signal });
  window.addEventListener('pageshow', (e) => {
    if (!e.persisted || signal.aborted) return;
    watchDpr();
    syncMetrics();
    schedule();
  }, { signal });

  schedule();
  return { presenter, machine, web, schedule, reloadShaders, dispose };
}
