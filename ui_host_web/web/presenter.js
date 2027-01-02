// Keeps what the machine has sent and draws it. The machine sends each instance, outline and image
// word once, so this is the only whole copy on the page: a renderer takes what changed since it
// last drew, and one made after its device was lost takes everything.

const INSTANCE_WORDS = 32;
// Copies are a whole number of texture rows long, so the WebGL2 renderer can upload rows.
const ROW_WORDS = 4096;
const RETRY_MS = [0, 250, 1000, 4000];

export class Region {
  constructor() {
    this.words = new Uint32Array(ROW_WORDS);
    this.length = 0;
    this.changes = [];
  }

  resize(length) {
    if (length > this.words.length) {
      const rows = Math.ceil(Math.max(length, this.words.length * 2) / ROW_WORDS);
      const next = new Uint32Array(rows * ROW_WORDS);
      next.set(this.words.subarray(0, this.length));
      this.words = next;
    }
    this.length = length;
  }

  // `bytes` may start anywhere in its buffer.
  write(start, bytes) {
    if (bytes.byteLength === 0) return;
    const end = start + (bytes.byteLength >> 2);
    if (end > this.length) this.resize(end);
    new Uint8Array(this.words.buffer).set(bytes, start * 4);
    this.changes.push([start, end]);
  }

  // `runs` holds `(first, count)` pairs of records of `size` words, and `bytes` the records.
  writeRuns(runs, bytes, size) {
    const run = new DataView(runs.buffer, runs.byteOffset, runs.byteLength);
    let from = 0;
    for (let at = 0; at < runs.byteLength; at += 8) {
      const end = from + run.getUint32(at + 4, true) * size * 4;
      this.write(run.getUint32(at, true) * size, bytes.subarray(from, end));
      from = end;
    }
  }

  // The changed ranges that are still part of the region, in words and in order.
  take() {
    const taken = [];
    for (const [start, end] of this.changes) {
      if (start < this.length) taken.push([start, Math.min(end, this.length)]);
    }
    this.changes = [];
    return taken.sort((a, b) => a[0] - b[0]);
  }
}

export class Scene {
  constructor() {
    this.instances = new Region();
    this.outlines = new Region();
    this.images = new Region();
    this.view = null;
  }

  get count() {
    return this.instances.length / INSTANCE_WORDS;
  }

  apply(frame) {
    if (!frame.rendered) return;
    const { instances, outlines, images } = this;
    instances.resize(frame.instance_count * INSTANCE_WORDS);
    instances.writeRuns(frame.instance_runs_le, frame.instances_le, INSTANCE_WORDS);
    outlines.write(frame.outlines_offset_words, frame.outlines_le);
    images.writeRuns(frame.images_runs_le, frame.images_le, 1);
    this.view = {
      width: frame.width,
      height: frame.height,
      scale: frame.scale,
      bg: [frame.bg_r, frame.bg_g, frame.bg_b],
    };
  }

  // Marks everything as changed, for a renderer that holds nothing yet.
  resend() {
    for (const region of [this.instances, this.outlines, this.images]) {
      region.changes = [[0, region.length]];
    }
  }
}

// `webGpu` and `webGl2` make a renderer on the canvas; `webGpu` may be null. `size` gives the
// canvas's size in pixels.
export async function createPresenter({ canvas, webGpu, webGl2, size, sleep = wait, signal, onRestored }) {
  const scene = new Scene();
  let renderer = null;
  let recovering = false;

  function draw(trace) {
    if (!renderer || !scene.view) {
      trace?.submitted(false);
      return false;
    }
    const [w, h] = size();
    const current = renderer;
    const notices = current.render(scene, w, h);
    // A successful submission without shader notices returns undefined.
    if (notices === false) {
      lost(current);
      trace?.submitted(false);
      return false;
    }
    trace?.submitted(true, notices);
    return true;
  }

  function adopt(next) {
    if (signal?.aborted) {
      next.dispose?.();
      return;
    }
    renderer = next;
    scene.resend();
    next.lost?.then(() => lost(next));
    if (draw()) onRestored?.();
  }

  // Canvas acquisition can fail before device.lost resolves. Retire only the
  // current device and let the existing retry loop handle a failed first redraw.
  function lost(current) {
    if (renderer !== current || signal?.aborted) return;
    renderer = null;
    current.dispose?.();
    if (!recovering) reopen();
  }

  async function reopen() {
    recovering = true;
    const page = canvas.ownerDocument ?? globalThis.document;
    try {
      let attempt = 0;
      while (!renderer && !signal?.aborted) {
        if (page?.hidden) await wait(null, signal, page);
        else await sleep(RETRY_MS[Math.min(attempt, RETRY_MS.length - 1)], signal, page);
        if (signal?.aborted || renderer) return;
        if (page?.hidden) continue;
        attempt++;
        let next;
        try {
          next = await webGpu();
        } catch (err) {
          if (!signal?.aborted) console.warn('WebGPU is not back yet:', err);
          continue;
        }
        if (renderer || page?.hidden) next.dispose?.();
        else adopt(next);
      }
    } finally {
      recovering = false;
    }
  }

  signal?.addEventListener('abort', () => {
    renderer?.dispose?.();
    renderer = null;
  }, { once: true });

  if (webGpu) {
    try {
      adopt(await webGpu());
    } catch (err) {
      console.warn('WebGPU unavailable, falling back to WebGL2:', err);
    }
  }
  signal?.throwIfAborted();
  if (!renderer) {
    let fallback = webGl2(canvas);
    if (!fallback && canvas.cloneNode) {
      // An acquired WebGPU context fixes the canvas mode even if configuration failed.
      const replacement = canvas.cloneNode(true);
      fallback = webGl2(replacement);
      if (fallback) {
        canvas.replaceWith(replacement);
        canvas = replacement;
      }
    }
    if (!fallback) throw Error('WebGL2 is not available');
    adopt(fallback);
  }
  canvas.addEventListener('webglcontextlost', (e) => {
    // Without this the browser never gives the context back.
    e.preventDefault();
    renderer = null;
  }, { signal });
  canvas.addEventListener('webglcontextrestored', () => {
    const restored = webGl2(canvas);
    if (restored) adopt(restored);
  }, { signal });

  return {
    canvas,
    scene,
    get backend() {
      return renderer ? renderer.backend : 'Restoring the GPU';
    },
    async reloadShaders(event, signal, selected) {
      const current = renderer;
      if (!current?.reloadShaders) throw Error('Shader reload requires an active WebGPU renderer');
      const edit = await current.reloadShaders(event, signal, selected);
      if (current !== renderer) throw new DOMException('WebGPU device changed', 'AbortError');
      return edit;
    },
    // Whether the browser has a new frame.
    present(frame, trace) {
      scene.apply(frame);
      if (!frame.rendered && !renderer?.shadersReady) return false;
      return draw(trace);
    },
  };
}

// A visibility change interrupts backoff. While hidden only visibility or
// teardown can wake the presenter, so no retry timer runs in the background.
function wait(ms, signal, page) {
  return new Promise(resolve => {
    const timer = ms === null ? null : setTimeout(done, ms);
    function done() {
      if (timer !== null) clearTimeout(timer);
      page?.removeEventListener?.('visibilitychange', done);
      signal?.removeEventListener('abort', done);
      resolve();
    }
    page?.addEventListener?.('visibilitychange', done);
    signal?.addEventListener('abort', done);
  });
}

// Device pixels, top left origin, half-open rectangles. Keep every covered
// pixel centre, including the SDF fringe. Horizontal writes [x,x+w) × [sy,ey).
// The source includes r more integer taps on either side of that rectangle.
function footprint(f, at, scale, width, height) {
  const fp = Math.fround;
  const filter = Math.max(scale, 0.25);
  const radius = Math.max(1, Math.min(16, Math.floor(fp(fp(f[at + 18] * filter) + 0.5))));
  const fringe = fp(0.5 * scale / filter);
  function axis(i, limit) {
    const l = Math.max(fp(fp(f[at + i] * scale) - fringe), fp(f[at + 24 + i] * scale));
    const r = Math.min(fp(fp(fp(f[at + i] + f[at + i + 2]) * scale) + fringe), fp(f[at + 26 + i] * scale));
    return [Math.max(0, Math.ceil(fp(l - 0.5))), Math.min(limit, Math.floor(fp(r - 0.5)) + 1)];
  }
  const [x, right] = axis(0, width);
  const [y, bottom] = axis(1, height);
  if (!(x < right && y < bottom)) return null;
  return { x, y, w: right - x, h: bottom - y, radius,
    sx: Math.max(0, x - radius), sy: Math.max(0, y - radius),
    ex: Math.min(width, right + radius), ey: Math.min(height, bottom + radius) };
}

// Regions are mutated in place. Compare ordered records and referenced atlas
// ranges with owned snapshots, including the effects of earlier panels.
export class Backdrops {
  constructor(create, destroy) {
    this.create = create;
    this.destroy = destroy;
    this.panels = [];
    this.used = 0;
  }

  trim(count = 0) {
    while (this.panels.length > count) this.destroy(this.panels.pop().texture);
  }

  begin() {
    this.used = 0;
  }

  end() {
    this.trim(this.used);
  }

  panel(scene, f, start, at, width, height) {
    const { instances, outlines, images, view } = scene;
    const words = instances.words;
    const scale = Math.fround(view.scale);
    const b = footprint(f, at, scale, width, height);
    if (!b) return null;
    const index = this.used++;
    let panel = this.panels[index];
    let hit = !!panel && panel.valid;
    if (!panel || panel.w !== b.w || panel.ey - panel.sy !== b.ey - b.sy) {
      if (panel) this.destroy(panel.texture);
      panel = { texture: this.create(b.w, b.ey - b.sy), parts: [] };
      this.panels[index] = panel;
      hit = false;
    }
    Object.assign(panel, b, { at, valid: false });
    let count = 0;
    let valid = true;
    const compare = (source, offset, length) => {
      if (offset + length > source.length) { valid = false; return; }
      let part = panel.parts[count++];
      if (!part || part.length !== length) {
        part = new Uint32Array(length);
        panel.parts[count - 1] = part;
        hit = false;
      }
      const data = source.words ?? source;
      for (let j = 0; j < length; j++) {
        const word = data[offset + j];
        if (part[j] !== word) { part[j] = word; hit = false; }
      }
    };
    const glyph = (base, size) => {
      compare(outlines, base * 4, size * 4);
      for (let j = base; valid && j < base + size; j++) {
        compare(outlines, outlines.words[j * 4] * 4, outlines.words[j * 4 + 1] * 8);
      }
    };
    const globals = new Float32Array([width, height, view.width, view.height, scale, start ? 0 : 1,
      ...(start ? [0, 0, 0] : view.bg)]);
    compare(new Uint32Array(globals.buffer), 0, globals.length);
    compare(words, at, INSTANCE_WORDS);
    const intersects = (x, y, right, bottom) => x < b.ex && right > b.sx && y < b.ey && bottom > b.sy;
    let prior = 0;
    for (let i = start; i < at; i += INSTANCE_WORDS) {
      const kind = words[i + 17];
      if (kind === 11) {
        while (prior < index && this.panels[prior].at < i) prior++;
        if (prior === index || this.panels[prior].at !== i) continue;
        const p = this.panels[prior];
        if (intersects(p.x, p.y, p.x + p.w, p.y + p.h)) {
          if (!p.hit) hit = false;
          compare([kind, prior], 0, 2);
        }
        continue;
      }
      if (kind === 15 || kind === 13) continue;
      const space = (words[i + 19] - 1) * INSTANCE_WORDS;
      const x = Math.fround(f[i] + (space >= 0 ? f[space] : 0));
      const y = Math.fround(f[i + 1] + (space >= 0 ? f[space + 1] : 0));
      if (kind !== 8 && kind !== 9 && !intersects(x * scale, y * scale,
        Math.fround(x + f[i + 2]) * scale, Math.fround(y + f[i + 3]) * scale)) continue;
      compare(words, i, INSTANCE_WORDS);
      if (space >= 0) compare(words, space, INSTANCE_WORDS);
      const base = words[i + 28], size = words[i + 29];
      if (kind === 7) {
        compare(images, base, (size & 65535) * (size >>> 16));
      } else if (kind === 2) {
        glyph(base, size);
      } else if (kind === 12) {
        const waves = words[i + 31] & 255, digits = words[i + 31] >>> 8;
        const end = i + (1 + waves + digits) * INSTANCE_WORDS;
        if (end > at) { valid = false; continue; }
        compare(words, i + INSTANCE_WORDS, (waves + digits) * INSTANCE_WORDS);
        for (let d = end - digits * INSTANCE_WORDS; d < end; d += INSTANCE_WORDS) {
          glyph(words[d + 28], words[d + 29]);
        }
      }
    }
    panel.hit = valid && hit && count === panel.parts.length;
    panel.parts.length = count;
    panel.valid = valid;
    return panel;
  }
}
