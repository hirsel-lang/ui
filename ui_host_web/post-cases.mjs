import { bend, boundary, ink, linear, opaque, over, pixel, points, record, width as W, height as H } from './scene-cases.mjs';

const inside = (x, y, [l, t, w, h]) => x >= l && y >= t && x < l + w && y < t + h;
const stored = rgba => rgba.map(v => Math.round(255 * v) / 255);

function chart(name, scale, side, path, nested = false, zoom = 1) {
  const pixels = values => values.map(v => v * zoom);
  const full = pixels([0, 0, W, H]), box = points(full, scale);
  const band = pixels([4, 10, 46, 22]), bar = pixels([16, 6, 24, 34]), marker = pixels([43, 13, 16, 6]);
  const teal = [0, 96 / 255, 77 / 255, 128 / 255], orange = [0.625, 0.125, 0, 0.625];
  const fill = linear(full, [0, 1], [[0, [0, 0.25, 0.75, 0.75]], [0.5, [0.5, 1, 0, 1]], [1, [0, 0, 0, 0]]], scale);
  const clip = boundary(9, pixels([7.25, 4.125, 49.5, 39.75]), scale, side, path);
  const records = [
    record(0, box, ink, { aux: [0, 0, 1] }),
    ...nested ? [record(8, box, null, { sigma: 0.5 })] : [],
    record(0, points(band, scale), teal),
    record(8, box, null, { sigma: 0.625 }),
    fill.row,
    record(0, points(bar, scale), orange),
    clip.row,
    ...nested ? [record(9, box)] : [],
    record(0, points(marker, scale), [1, 1, 1, 1], { aux: [0, 0, 1] }),
  ];
  return {
    name, records, scale, tolerance: 2,
    expected(x, y) {
      x += 0.5;
      y += 0.5;
      // The final draw clears depth. Only its opaque marker can write a new value.
      if (inside(x, y, marker)) return [255, 255, 255, 255, opaque(records.length - 1)];
      let backdrop = nested ? [0, 0, 0, 0] : ink;
      if (inside(x, y, band)) backdrop = stored(over(teal, backdrop));
      let children = stored(fill.sample(x, y));
      if (inside(x, y, bar)) children = stored(over(orange, children));
      const coverage = unit(0.5 + clip.distance(x, y));
      const panel = stored(over(children, backdrop, coverage * 0.625));
      return pixel(nested ? over(panel, ink, 0.5) : panel, 1);
    },
  };
}

const charts = [
  chart('gradient below a curve with overlapping children', 1, 4, bend),
  chart('same chart after moving the seam', 1, 4, [0.125, 0.6875, 0.25, -0.5, 1, 0]),
  chart('above a horizontal seam at double scale', 2, 3, [0.125, 0.75, 0.5625, 0.5625, 0.5625, 0.5625]),
  chart('curved left reveal in a fading parent', 2, 1, bend, true),
  chart('right reveal after moving the controls', 2, 2, [0.25, 0.5, 0.5, 1.25, -0.25, 0.5], true),
];

const cases = [
  { name: 'opacity', opacity: 0.375 },
  { name: 'clamped opacity', opacity: 1.25 },
  { name: 'transparent layer', opacity: -0.5 },
  ...charts,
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

function scene(fixture) {
  if (fixture.records) return { scale: fixture.scale, words: fixture.records.flat() };
  const { rect, radii, clip = [0, 0, W, H], corners, opacity, radius, scale = 1 } = fixture;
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

function reference(x, y, fixture) {
  if (fixture.expected) return fixture.expected(x, y).slice(0, 3);
  const { rect, radii = [0, 0, 0, 0], clip, corners, radius, opacity } = fixture;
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

export { W, H, cases, chart, charts, scene, reference };
