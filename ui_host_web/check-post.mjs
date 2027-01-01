import assert from 'node:assert/strict';
import { readFile } from 'node:fs/promises';
import { createRequire } from 'node:module';

const { chromium } = createRequire(new URL('../tools/studio/package.json', import.meta.url))('playwright-core');
const web = new URL('./web/', import.meta.url);
const W = 64, H = 48;
const cases = [
  { name: 'opacity', opacity: 0.375 },
  { name: 'clamped opacity', opacity: 1.25 },
  { name: 'transparent layer', opacity: -0.5 },
  { name: 'edge taps', rect: [0, 0, W, H], radius: 1 },
  { name: 'maximum blur', rect: [0, 0, W, H], radius: 16 },
  { name: 'asymmetric corners', rect: [9, 8, 39, 31], radii: [13, -12, 8, -9], radius: 4 },
  { name: 'fractional panel', rect: [5.25, 4.875, 41.5, 33.25], radii: [-11, -7, 0, 3], radius: 2 },
  { name: 'rounded clip', rect: [0, 0, W, H], clip: [8, 10, 54, 40], corners: [6, 12, 4, 10], radius: 3, scale: 2 },
  { name: 'squircle and clip', rect: [2, 4, 56, 42], radii: [-18, 8, -16, 10],
    clip: [6, 2, 54, 44], corners: [12, 4, 8, 6], radius: 5, scale: 2 },
];

function tile(x, y) {
  const i = x >> 2, j = y >> 2;
  return [(i * 43 + j * 7) & 255, (i * 5 + j * 53) & 255, (i ^ j) & 1 ? 255 : 0];
}

function scene({ rect, radii, clip = [0, 0, W, H], corners, opacity, radius, scale = 1 }) {
  const records = [];
  function record(kind, bounds, color = [0, 0, 0], param = 0) {
    const words = new Uint32Array(32);
    const f = new Float32Array(words.buffer);
    f.set(bounds.map(x => x / scale));
    f.set([...color.map(c => c / 255), 1], 8);
    words[17] = kind;
    f[18] = param;
    f.set([0, 0, W / scale, H / scale], 24);
    words[30] = kind === 0 ? 1 : 0;
    records.push(words);
    return { words, f };
  }
  for (let y = 0; y < H; y += 4) {
    for (let x = 0; x < W; x += 4) record(0, [x, y, 4, 4], tile(x, y));
  }
  if (rect) {
    const { words, f } = record(11, rect, undefined, radius / scale);
    if (radii) f.set(radii.map(x => x / scale), 4);
    f.set(clip.map(x => x / scale), 24);
    if (corners) corners.forEach((v, i) => { words[30] |= (2 * v / scale) << (4 + 7 * i); });
  } else {
    record(8, [0, 0, W, H], undefined, opacity);
    record(0, [0, 0, W, H], [32, 224, 96]);
    record(9, [0, 0, W, H]);
  }
  return { scale, words: records.flatMap(row => [...row]) };
}

const unit = x => Math.min(1, Math.max(0, x));

// Pixel distances from the nearest two edges in device space.
function coverage(x, y, [left, top, right, bottom], corners) {
  const inside = x * 2 < left + right ? [0, 3] : [1, 2];
  const corner = corners[y * 2 < top + bottom ? inside[0] : inside[1]];
  const r = Math.min(Math.abs(corner), (right - left) / 2, (bottom - top) / 2);
  const a = Math.min(x - left, right - x), b = Math.min(y - top, bottom - y);
  if (a >= r || b >= r) return unit(0.5 + Math.min(a, b));
  const norm = corner < 0 ? Math.cbrt((r - a) ** 3 + (r - b) ** 3) : Math.hypot(r - a, r - b);
  return unit(0.5 + r - norm);
}

function reference(x, y, { rect, radii = [0, 0, 0, 0], clip, corners, radius, opacity }) {
  const original = tile(x, y);
  let alpha, rgb;
  if (rect) {
    const [l, t, w, h] = rect;
    alpha = coverage(x + 0.5, y + 0.5, [l, t, l + w, t + h], radii);
    if (clip) alpha *= coverage(x + 0.5, y + 0.5, clip, corners);
    if (!alpha) return original;
    // Independent 2D sum. The renderer quantizes its intermediate horizontal pass to UNORM8.
    const sum = [0, 0, 0];
    for (let i = x - radius; i <= x + radius; ++i) {
      for (let j = y - radius; j <= y + radius; ++j) {
        const sample = tile(Math.min(W - 1, Math.max(0, i)), Math.min(H - 1, Math.max(0, j)));
        for (let c = 0; c < 3; ++c) sum[c] += sample[c];
      }
    }
    rgb = sum.map(c => c / (2 * radius + 1) ** 2);
  } else {
    alpha = unit(opacity);
    rgb = [32, 224, 96];
  }
  return rgb.map((v, i) => Math.round(original[i] * (1 - alpha) + v * alpha));
}

const chrome = process.env.STUDIO_CHROME || 'chrome';
const browser = await chromium.launch({
  ...(chrome.includes('/') ? { executablePath: chrome } : { channel: chrome }),
  args: ['--enable-unsafe-webgpu', '--enable-unsafe-swiftshader', '--use-vulkan=swiftshader',
    '--enable-features=Vulkan', '--use-angle=vulkan'],
});
try {
  const page = await browser.newPage();
  const errors = [];
  page.on('console', m => { if (m.type() === 'error') errors.push(m.text()); });
  await page.route('**/*', async route => {
    const path = new URL(route.request().url()).pathname.slice(1);
    if (!path) return route.fulfill({ contentType: 'text/html', body: '<!doctype html>' });
    if (!['presenter.js', 'renderer_webgpu.js', 'shaders/uber.wgsl', 'shaders/post.wgsl'].includes(path)) {
      return route.abort();
    }
    return route.fulfill({ contentType: path.endsWith('.js') ? 'text/javascript' : 'text/plain',
      body: await readFile(new URL(path, web)) });
  });
  await page.goto('https://ui.test.invalid/');
  const adapter = await page.evaluate(async ([width, height]) => {
    const { createWebGpuRenderer } = await import('/renderer_webgpu.js');
    const { Scene } = await import('/presenter.js');
    const canvas = document.createElement('canvas');
    canvas.width = width;
    canvas.height = height;
    const renderer = await createWebGpuRenderer(canvas, '/shaders');
    const read = new OffscreenCanvas(width, height).getContext('2d', { willReadFrequently: true });
    window.draw = ({ scale, words }) => {
      const scene = new Scene();
      scene.view = { width: width / scale, height: height / scale, scale, bg: [0, 0, 0] };
      scene.instances.write(0, new Uint8Array(new Uint32Array(words).buffer));
      renderer.render(scene, width, height);
      read.drawImage(canvas, 0, 0);
      return [...read.getImageData(0, 0, width, height).data];
    };
    const { info } = await navigator.gpu.requestAdapter();
    return [info.vendor, info.architecture];
  }, [W, H]);
  console.log(browser.version(), ...adapter);
  for (const fixture of cases) {
    const pixels = await page.evaluate(input => window.draw(input), scene(fixture));
    let worst = 0;
    for (let y = 0; y < H; y++) for (let x = 0; x < W; x++) {
      const expected = reference(x, y, fixture);
      const actual = pixels.slice(4 * (y * W + x), 4 * (y * W + x) + 3);
      const delta = Math.max(...expected.map((v, c) => Math.abs(v - actual[c])));
      assert(delta <= 2, `${fixture.name} at (${x},${y}) expected ${expected}, got ${actual}`);
      worst = Math.max(worst, delta);
    }
    console.log(`${fixture.name} passed ${W * H} pixels, max channel difference ${worst}`);
  }
  assert.deepEqual(errors, []);
} finally {
  await browser.close();
}
