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
export async function createPresenter({ canvas, webGpu, webGl2, size, sleep = wait, signal }) {
  const scene = new Scene();
  let renderer = null;

  function draw() {
    if (!renderer || !scene.view) return false;
    const [w, h] = size();
    renderer.render(scene, w, h);
    return true;
  }

  function adopt(next) {
    if (signal?.aborted) {
      next.dispose?.();
      return;
    }
    renderer = next;
    scene.resend();
    if (next.lost) {
      next.lost.then(() => {
        if (signal?.aborted || renderer !== next) return;
        renderer = null;
        reopen();
      });
    }
    draw();
  }

  async function reopen() {
    for (let attempt = 0; !renderer && !signal?.aborted; attempt++) {
      await sleep(RETRY_MS[Math.min(attempt, RETRY_MS.length - 1)]);
      if (signal?.aborted) return;
      try {
        adopt(await webGpu());
      } catch (err) {
        if (!signal?.aborted) console.warn('WebGPU is not back yet:', err);
      }
    }
  }

  canvas.addEventListener('webglcontextlost', (e) => {
    // Without this the browser never gives the context back.
    e.preventDefault();
    renderer = null;
  }, { signal });
  canvas.addEventListener('webglcontextrestored', () => adopt(webGl2()), { signal });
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
  if (!renderer) adopt(webGl2());

  return {
    scene,
    get backend() {
      return renderer ? renderer.backend : 'Restoring the GPU';
    },
    // Whether the browser has a new frame.
    present(frame) {
      scene.apply(frame);
      return frame.rendered && draw();
    },
  };
}

function wait(ms) {
  return new Promise((done) => setTimeout(done, ms));
}
