const width = 64, height = 48;
const red = [1, 0, 0, 1], green = [0, 1, 0, 1], white = [1, 1, 1, 1];
const black = [0, 0, 0, 255, 1];
const words = values => [...new Uint32Array(new Float32Array(values).buffer)];

function record(kind, rect, fill, opts = {}) {
  const u = new Uint32Array(32), f = new Float32Array(u.buffer);
  f.set(rect);
  if (opts.radii) f.set(opts.radii, 4);
  if (fill) f.set(fill, 8);
  if (opts.border) f.set(opts.border, 12);
  f[16] = opts.stroke ?? 0;
  u[17] = kind;
  f[18] = opts.sigma ?? 0;
  u[19] = opts.space ?? 0;
  if (opts.uv) f.set(opts.uv, 20);
  f.set(opts.clip ?? [-128, -128, 128, 128], 24);
  if (opts.aux) u.set(opts.aux, 28);
  return [...u];
}

const texels = [0xff0000ff, 0xff00ff00, 0xffff0000, 0xff3f7fbf];
const glyph = [
  0, 0, 0, 0, 2, 2, 0, 0,
  ...words([0.25, 0, 0.25, 0.5, 0.25, 1, 0, 0]),
  ...words([0.75, 1, 0.75, 0.5, 0.75, 0, 0, 0]),
];
const layer = [record(8, [0, 0, width, height], null, { sigma: 1 }), record(9, [0, 0, width, height])];
function opaque(id, count = 0) {
  // WGSL permits a fused multiply/subtract. Accept only the two exact fp32
  // evaluations of the depth expression. Reference and rebased depths stay exact.
  const product = (id + 1) * Math.fround(0.9 / Math.max(16, count + 2));
  return [Math.fround(1 - Math.fround(product)), Math.fround(1 - product)];
}
const fixtures = [
  {
    name: 'clipped depth after firstInstance 11', drawRange: [11, 2],
    records: [
      record(15, [3, 4, 0, 0], null, { clip: [19, 12, 50, 29] }),
      ...Array.from({ length: 8 }, () => record(15, [0, 0, 0, 0])), ...layer,
      record(0, [3, 4, 50, 40], red, { aux: [0, 0, 1] }),
      record(0, [0, 0, 49, 41], green, { space: 1, clip: [11, 7, 43, 33], aux: [0, 0, 1] }),
    ],
    expected(x, y) {
      if (x >= 19 && x < 46 && y >= 12 && y < 29) return [0, 255, 0, 255, opaque(12)];
      if (x >= 3 && x < 53 && y >= 4 && y < 44) return [255, 0, 0, 255, opaque(11)];
      return black;
    },
  },
  {
    name: 'glyph band winding',
    records: [record(2, [4, 6, 16, 16], green,
      { uv: [0, 0, 1, 1], border: [0, 1], sigma: 1 / 16, aux: [1, 1] })],
    outlines: glyph,
    expected(x, y) { return x >= 8 && x < 16 && y >= 6 && y < 22 ? [0, 255, 0, 255, 1] : black; },
  },
  {
    name: 'glyph baseline at each vertical sample', scale: 2, outlines: glyph,
    records: Array.from({ length: 4 }, (_, i) => {
      const baseline = (42 + (2 * i + 1) / 8) / 2;
      return record(2, [8 * i + 0.5, baseline - 11, 7, 12], [0, 0.8, 0, 1], {
        uv: [0.15, -0.1, 0.85, 1.1], border: [0, 1, 10], sigma: 0.1, aux: [1, 1],
      });
    }),
    expected(x, y) {
      if (x % 16 < 3 || x % 16 >= 13 || y < 22 || y > 42) return black;
      const i = Math.floor(x / 16);
      const covered = y === 22 ? 3 - i : y === 42 ? i + 1 : 4;
      return [0, 51 * covered, 0, 255, 1];
    },
  },
  {
    name: 'bilinear image through the final texel',
    records: [record(7, [4, 5, 32, 28], white, { uv: [0, 0, 1, 1], aux: [2, 0x20002] })],
    images: [0xffffffff, 0xff000000, ...texels],
    expected(x, y) {
      if (x < 4 || x >= 36 || y < 5 || y >= 33) return black;
      const clamp = f => Math.max(0, Math.min(1, f));
      const u = clamp((x + 0.5 - 4) / 16 - 0.5), v = clamp((y + 0.5 - 5) / 14 - 0.5);
      const rgb = [0, 8, 16].map(k => {
        const [a, b, c, d] = texels.map(t => t >>> k & 255);
        return Math.round(((1 - u) * a + u * b) * (1 - v) + ((1 - u) * c + u * d) * v);
      });
      return [...rgb, 255, 1];
    },
    tolerance: 1,
  },
];

const unit = v => Math.max(0, Math.min(1, v));
const rgb = (r, g = 0, b = 0) => [r, g, b].map(v => Math.round(unit(v) * 255)).concat([255, 1]);
const full = [0, 0, width, height];
const square = [8, 8, 40, 32];
const edge = (x, y) => Math.min(x + 0.5 - 8, 48 - x - 0.5, y + 0.5 - 8, 40 - y - 0.5);
const coverage = (x, y) => unit(0.5 + edge(x, y));
function rounded(x, y, [l, t, r, b], radii) {
  const raw = radii[y < (t + b) / 2 ? x < (l + r) / 2 ? 0 : 1 : x < (l + r) / 2 ? 3 : 2];
  const radius = Math.min(Math.abs(raw), (r - l) / 2, (b - t) / 2);
  const dx = Math.min(x - l, r - x), dy = Math.min(y - t, b - y);
  if (Math.max(dx, dy) >= radius) return Math.min(dx, dy);
  const power = raw < 0 ? 3 : 2;
  return radius - ((radius - dx) ** power + (radius - dy) ** power) ** (1 / power);
}
const interval = (x, lo, hi, sigma) => {
  // Integrate the Gaussian over the covered interval by a midpoint rule.
  let sum = 0;
  for (let i = 0; i < 128; i++) {
    const t = (lo + (hi - lo) * (i + 0.5) / 128 - x) / sigma;
    sum += Math.exp(-t * t / 2);
  }
  return sum * (hi - lo) / (128 * sigma * Math.sqrt(2 * Math.PI));
};
const shadow = (x, y) => interval(x + 0.5, 14, 42, 4) * interval(y + 0.5, 14, 34, 4);
const curve = glyph.slice();
curve.splice(8, 16, ...words([0.25, 0, 0, 0, 0.25, 1, 0, 0, 0.75, 1, 1, 0, 0.75, 0, 0, 0]));
fixtures.push(
  {
    name: 'empty image dimensions',
    records: [0, 1, 0x10000].map(size =>
      record(7, full, white, { uv: [0, 0, 1, 1], aux: [0, size] })),
    images: [0xffffffff],
    expected: () => black,
  },
  {
    name: 'premultiplied one-texel image over opaque background',
    records: [record(0, full, green, { aux: [0, 0, 1] }),
      record(7, full, white, { uv: [-1, -1, 2, 2], aux: [3, 0x10001] })],
    images: [0xffffffff, 0xffffffff, 0xffffffff, 0x80000080],
    expected: () => [128, 127, 0, 255, opaque(0)],
  },
  {
    name: 'empty glyph bands',
    records: [record(2, full, green, { uv: [0, 0, 1, 1], border: [0, 1], sigma: 1 / 48, aux: [1, 0] })],
    outlines: glyph,
    expected: () => black,
  },
  {
    name: 'quadratic glyph with fractional origin',
    records: [record(2, [11.25, 8, 32, 32], white,
      { uv: [0, 0, 1, 1], border: [0, 1], sigma: 1 / 32, aux: [1, 1] })],
    outlines: curve, tolerance: 1,
    expected(x, y) {
      if (y < 8 || y >= 40) return black;
      let alpha = 0;
      for (let i = 0; i < 4; i++) {
        const t = Math.sqrt((40 - y - (i + 0.5) / 4) / 32);
        const left = 11.25 + 8 * ((1 - t) ** 2 + t * t);
        const right = 54.5 - left;
        alpha += (unit(right - x) - unit(left - x)) / 4;
      }
      return rgb(alpha, alpha, alpha);
    },
  },
  {
    name: 'border',
    records: [record(0, square, red, { border: green, stroke: 3 })],
    expected(x, y) {
      const t = edge(x, y);
      return t < 0 ? black : t < 3 ? rgb(0, 1) : rgb(1);
    },
  },
  {
    name: 'fractional edge and opaque flag',
    records: [record(0, [8.25, 8, 40.5, 32], red, { aux: [0, 0, 1] })], tolerance: 1,
    expected(x, y) {
      return rgb(y >= 8 && y < 40 ? Math.min(x + 1 - 8.25, 48.75 - x) : 0);
    },
  },
  {
    name: 'translated segment',
    records: [record(15, [6, 2, 0, 0]),
      record(5, [-6, -2, width, height], red, { uv: [8, 10, 40, 34], stroke: 2.75, space: 1 })],
    tolerance: 1,
    expected(x, y) {
      const a = x + 0.5 - 14, b = y + 0.5 - 12, t = unit((4 * a + 3 * b) / 200);
      return rgb(3.25 - Math.hypot(a - t * 32, b - t * 24));
    },
  },
  {
    name: 'rounded arc',
    records: [record(14, square, red, { uv: [12, 0, 0.25], stroke: 2.75 })], tolerance: 1,
    expected(x, y) {
      const a = x + 0.5 - 28, b = y + 0.5 - 24;
      const d = a >= 0 && b <= 0 ? Math.abs(Math.hypot(a, b) - 12)
        : Math.min(Math.hypot(a, b + 12), Math.hypot(a - 12, b));
      return rgb(3.25 - d);
    },
  },
  {
    name: 'dashed border',
    records: [record(10, square, red, { uv: [3], sigma: 5, stroke: 2 })], tolerance: 1,
    expected(x, y) {
      const distance = edge(x, y);
      if (distance < 0 || distance >= 2) return black;
      const left = x + 0.5 - 8, top = y + 0.5 - 8;
      const arc = distance === top ? left : distance === 32 - top ? 112 - left :
        distance === 40 - left ? 40 + top : 144 - top;
      return rgb(Math.min(arc % 8, 5 - arc % 8));
    },
  },
  {
    name: 'Gaussian shadow',
    records: [record(1, full, red, { uv: [14, 14, 42, 34], sigma: 4 })], tolerance: 1,
    expected: (x, y) => rgb(shadow(x, y)),
  },
  {
    name: 'inset shadow',
    records: [record(3, square, red, { uv: [14, 14, 42, 34], sigma: 4 })], tolerance: 1,
    expected: (x, y) => rgb(coverage(x, y) * (1 - shadow(x, y))),
  },
  {
    name: 'nested layer opacity',
    records: [record(0, full, red), record(8, full, null, { sigma: 0.5 }),
      record(8, full, null, { sigma: 0.5 }), record(0, square, green), layer[1], layer[1]],
    tolerance: 1,
    expected(x, y) { const g = coverage(x, y) / 4; return rgb(1 - g, g); },
  },
);

// Geometry for the oracle is in device pixels. Only the records use UI points.
const points = (v, scale) => v.map(x => x / scale);
const over = (src, dst, amount = 1) => src.map((v, i) => v * amount + dst[i] * (1 - src[3] * amount));
const pixel = (color, z) => [...color.map(v => Math.round(unit(v) * 255)), z];
function packed(color) {
  const [r, g, b, a] = color.map(v => Math.round(v * 65535));
  return [(r | (g << 16)) >>> 0, (b | (a << 16)) >>> 0];
}

function linear(rect, [dx, dy], stops, scale) {
  const slots = Array.from({ length: 4 }, (_, i) => stops[Math.min(i, stops.length - 1)]);
  const row = record(4, points(rect, scale), null, {
    stroke: dx, sigma: dy, uv: slots.map(s => s[0]), aux: [stops.length],
  });
  row.splice(8, 8, ...slots.flatMap(s => packed(s[1])));

  // Project the four corners to get the interval, then search from the last stop.
  const [l, t, w, h] = rect;
  const corners = [0, dx * w, dy * h, dx * w + dy * h];
  const low = Math.min(...corners), span = Math.max(...corners) - low;
  function sample(x, y) {
    if (x < l || y < t || x >= l + w || y >= t + h) return [0, 0, 0, 0];
    const u = ((x - l) * dx + (y - t) * dy - low) / span;
    const i = stops.findLastIndex(([at]) => at <= u);
    if (i < 0) return stops[0][1];
    const [a, from] = stops[i];
    if (i === stops.length - 1) return from;
    const [b, to] = stops[i + 1];
    return from.map((v, j) => ((b - u) * v + (u - a) * to[j]) / (b - a));
  }
  return { row, sample };
}

const ink = [20 / 255, 40 / 255, 80 / 255, 1];
const clear = [0, 0, 0, 0];
const cyan = [0, 1, 1, 1];
const amber = [0.75, 0.375, 0, 0.75];
function gradient(name, scale, direction, stops, canvas) {
  const ramp = linear(canvas ?? [7, 4, 50, 40], direction, stops, scale);
  return {
    name, scale, tolerance: 1,
    records: [record(0, points(canvas ?? full, scale), ink, { aux: [0, 0, 1] }), ramp.row],
    expected(x, y) { return pixel(over(ramp.sample(x + 0.5, y + 0.5), ink), opaque(0)); },
  };
}

function boundary(kind, rect, scale, side, controls, opts = {}) {
  const [u1, u2, ...v] = controls;
  const [l, t, w, h] = rect;
  const vertical = side <= 2;
  const length = vertical ? h : w, span = vertical ? w : h;
  const axis = [0, u1, u2, 1];
  // The maximum second difference bounds the chord error at 1x by 3D / (4N²).
  const delta = (a, i) => a[i] - 2 * a[i + 1] + a[i + 2];
  const bound = Math.max(...[0, 1].map(i => Math.hypot(length * delta(axis, i), span * delta(v, i))));
  const count = Math.max(1, Math.ceil(Math.sqrt(12 * bound / scale)));
  const row = record(kind, points(rect, scale), null, {
    ...opts, border: [0, 0, u1, u2], uv: v, aux: [side, count],
  });
  const steps = Math.ceil(count * Math.sqrt(scale));
  const path = Array.from({ length: steps + 1 }, (_, i) => {
    const s = i / steps, q = 1 - s;
    const cubic = (a, b, c, d) => q ** 3 * a + 3 * s * q * (q * b + s * c) + s ** 3 * d;
    return [cubic(...axis) * length, cubic(...v) * span];
  });
  // Exhaustively measure the open path. The crossing sets the sign independently
  // of which finite segment or endpoint happens to be nearest.
  function distance(x, y) {
    if (x < l || y < t || x >= l + w || y >= t + h) return -Infinity;
    const [u, v] = vertical ? [y - t, x - l] : [x - l, y - t];
    let best = Infinity, lesser;
    for (let i = 1; i < path.length; ++i) {
      const [a, b] = path[i - 1], [c, d] = path[i];
      const du = c - a, dv = d - b;
      if (u >= a && u <= c) lesser = (v - b) * du <= (u - a) * dv;
      const along = unit(((u - a) * du + (v - b) * dv) / (du ** 2 + dv ** 2));
      best = Math.min(best, Math.hypot(u - a - along * du, v - b - along * dv));
    }
    return lesser === (side === 1 || side === 3) ? best : -best;
  }
  return { row, distance };
}

const bend = [0.125, 0.6875, 0.75, -0.625, 1.25, 0.1875];
function edgePaint(name, scale, side, fill, stroke, glow, { line = false, path = bend, zoom = 1 } = {}) {
  const pixels = values => values.map(v => v * zoom);
  const rect = pixels([6, 6, 52, 36]), bounds = pixels([6, 6, 58, 42]);
  const clip = line ? bounds : pixels([7, 6, 58, 39]);
  const radii = line ? [0, 0, 0, 0] : pixels([11, -9, 6, -12]);
  const controls = line ? [1 / 3, 2 / 3, 0.125, 0.375, 0.625, 0.875] : path;
  stroke *= zoom;
  glow *= zoom;
  const { row, distance } = boundary(16, rect, scale, side, controls, {
    radii: points(radii, scale), clip: points(clip, scale), stroke: stroke / scale, sigma: glow / scale,
  });
  const halo = [0.125, 0.5, 0.75, 0.75];
  row.splice(8, 6, ...packed(fill), ...packed(amber), ...packed(halo));
  return {
    name, scale, tolerance: 1,
    records: [record(0, points(pixels(full), scale), ink, { aux: [0, 0, 1] }), row],
    expected(x, y) {
      x += 0.5;
      y += 0.5;
      if (x < clip[0] || y < clip[1] || x >= clip[2] || y >= clip[3]) return pixel(ink, opaque(0));
      const d = distance(x, y), outside = Math.abs(d) - stroke / 2;
      const body = over(fill, clear, unit(0.5 + d));
      const lit = over(halo, body, glow ? unit(1 - outside / glow) ** 2 : 0);
      const paint = over(amber, lit, stroke ? unit(0.5 - outside) : 0);
      const mask = unit(0.5 + rounded(x, y, bounds, radii));
      return pixel(over(paint, ink, mask), opaque(0));
    },
  };
}

const brushes = [
  {
    name: 'gradient at double scale',
    records: [linear(square, [0, 1], [[0, red], [1, green]], 2).row], scale: 2, tolerance: 1,
    expected(x, y) {
      const g = (y + 0.5 - 8) / 32;
      return edge(x, y) < 0 ? black : rgb(1 - g, g);
    },
  },
  gradient('three positioned stops down the diagonal', 1, [1, 0.5], [[0.125, cyan], [0.375, amber], [0.875, clear]]),
  gradient('four stops up the diagonal', 2, [-0.5, -1], [[0, white], [0.25, clear], [0.625, amber], [1, green]]),
  gradient('rightward hard stop on a pixel center', 1, [1, 0], [[0.07, red], [0.07, cyan], [0.8, amber]]),
  gradient('leftward interior hard stop', 2, [-1, 0], [[0, red], [0.25, green], [0.25, white], [1, clear]]),
  gradient('upward repeated last stop', 1, [0, -1], [[0.2, green], [0.6875, amber], [0.6875, cyan]]),
  gradient('angled interior hard stop', 2, [1, -1], [[0.125, amber], [0.375, red], [0.375, cyan], [0.875, white]]),
  edgePaint('rounded left fill with stroke and glow', 1, 1, [0, 0.25, 0, 0.5], 2.75, 6),
  edgePaint('rounded right fill without stroke', 2, 2, cyan, 0, 0),
  edgePaint('rounded above with stroke', 2, 3, green, 3, 0),
  edgePaint('rounded below with glow', 1, 4, red, 0, 4.5),
  edgePaint('open line with round endpoints', 1, 3, clear, 4.5, 0, { line: true }),
  edgePaint('glow only at double scale', 2, 4, clear, 0, 5, { line: true }),
];
fixtures.push(...brushes);

function cards(pitch, ticks, dx, dy, waves, digits, shift = 0) {
  const pulse = record(13, [0, 0, 0, 0], red,
    { radii: [0.5 + shift, 0.5 - shift, 0.62, 3], border: [6, 0.76] });
  const digit = record(13, [0, 0, 0, 0], null, { radii: [0.125, 0, 0.875, 1], border: [0.91], aux: [1, 1] });
  const field = record(12, full, white, { radii: [dx + shift, dy - shift, pitch], uv: [ticks >>> 12, ticks & 4095, 0.625, 0.93],
    aux: [0xfffffff0 - shift, 0x7ffffff0 + shift, 0, (waves ? 1 : 0) + (digits ? 10 * 256 : 0)] });
  return { name: `card pitch ${pitch}, ticks ${ticks}, offset ${dx} ${dy}, waves ${waves}, digits ${digits}`,
    records: [field, ...waves ? [pulse] : [], ...digits ? Array(10).fill(digit) : []],
    tolerance: 2, outlines: digits ? curve : [] };
}
const unpack = mask => [4, 11, 18, 25].map(shift => ((mask >>> shift) & 127) / 2);
fixtures.push(
  {
    name: 'rounded shadow',
    records: [record(1, full, white, { radii: [4, 8, 2, 13], sigma: 2.5, uv: [9, 8, 55, 37] })],
    tolerance: 1,
    expected(x, y) {
      // Four vertical integration slices, each with a numerically integrated horizontal Gaussian.
      const radius = y < 22 ? x < 32 ? 4 : 8 : x < 32 ? 13 : 2;
      const low = Math.max(8, y + 0.5 - 7.5), high = Math.min(37, y + 0.5 + 7.5);
      if (high <= low) return black;
      const step = (high - low) / 4;
      let sum = 0;
      for (let i = 0; i < 4; i++) {
        const row = low + (i + 0.5) * step;
        const corner = Math.max(0, radius - Math.min(row - 8, 37 - row));
        const shrink = radius - Math.sqrt(radius ** 2 - corner ** 2);
        const t = (row - y - 0.5) / 2.5;
        sum += interval(x + 0.5, 9 + shrink, 55 - shrink, 2.5) * Math.exp(-t * t / 2);
      }
      const a = sum * step / (2.5 * Math.sqrt(2 * Math.PI));
      return rgb(a, a, a);
    },
  },
  { name: 'continuous corners', records: [record(0, square, white, { radii: [5, -12, 4, -7], stroke: 2.25, border: red })],
    tolerance: 1,
    expected(x, y) {
      const k = 0.5 + rounded(x + 0.5, y + 0.5, [8, 8, 48, 40], [5, -12, 4, -7]);
      return rgb(k, k - 2.25, k - 2.25);
    } },
  { name: 'rounded clip and shifted space', records: [record(15, [9, 6, 0, 0], null,
      { clip: [8, 5, 52, 33], aux: [0, 0, 0x2850a140] }),
    record(0, [-6, -3, 60, 42], green, { space: 1, clip: [2, 0, 48, 34], aux: [0, 0, 0x20408100] })],
    tolerance: 1,
    expected(x, y) {
      const outer = rounded(x + 0.5, y + 0.5, [8, 5, 52, 33], unpack(0x2850a140));
      const inner = rounded(x + 0.5, y + 0.5, [11, 6, 57, 40], unpack(0x20408100));
      return rgb(0, unit(0.5 + outer) * unit(0.5 + inner));
    } },
);
const controls = [1, 5, 13.25, 24, 42, 56].flatMap(pitch => [
  [pitch, 0, -0.02, 0.14, false, false],
  [pitch, 0xfffffff1, -0.42, 0.2, true, true],
  [pitch, 0x80000007, -2.72, 0.13, false, true],
]);

// At one pixel per card only the area-weighted background remains. Compute it from
// integer world and clock coordinates so a lossy float conversion cannot pass by rebasing.
function microCard(x, y, ticks) {
  const seed = 0x9e3779b9;
  function hash(x) {
    x = Math.imul(x ^ x >>> 16, 0x7feb352d);
    x = Math.imul(x ^ x >>> 15, 0x846ca68b);
    return (x ^ x >>> 16) >>> 0;
  }
  const h = hash(x - 16 + hash(y + 0x7ffffff0 + seed));
  const sample = n => (hash(n) >>> 8) / 2 ** 24;
  const mix = (a, b, t) => a.map((v, i) => v * (1 - t) + b[i] * t);
  function motion(slider, decay, freq, ratio) {
    const key = hash(h + (slider ? 1 : 2));
    const period = slider ? 8 + (key & 65535) % 13 : 10 + (key & 65535) % 27;
    const fraction = Math.fround(0.625 + sample(key ^ 0x68bc21eb));
    const step = (ticks + (key >>> 16) % period + period + Math.floor(fraction)) >>> 0;
    const epoch = Math.floor(step / period);
    const t = (step % period + fraction % 1) / 4;
    const phase = n => key ^ Math.imul(seed, n);
    const value = n => slider ? 0.06 + 0.9 * sample(phase(n)) : hash(phase(n)) >>> 31;
    const spring = Math.exp(-decay * t) * (Math.cos(freq * t) + ratio * Math.sin(freq * t));
    return unit(value(epoch) + (value(epoch - 1) - value(epoch)) * spring);
  }
  const on = motion(false, 7.14, 15.43, 0.4628);
  const slider = motion(true, 3.8, 9.25, 0.4108);
  const accent = mix([0.38, 0.52, 1], [0.3, 0.76, 0.9], 0.6 * sample(h + 3));
  const bg = mix([0.11, 0.118, 0.18], accent, 0.09 + 0.17 * on);
  const groove = mix(bg, [0.035, 0.039, 0.07], 0.55);
  const fill = mix([0.2, 0.212, 0.3], accent, 0.35 + 0.65 * on);
  const track = mix([0.275, 0.29, 0.38], accent, on);
  const digits = mix([0.47, 0.498, 0.62], [0.835, 0.867, 0.965], on);
  const body = mix(bg, mix(groove, fill, (1 + 5 * slider) / 6), 0.098);
  const control = mix(mix(body, track, 0.057), [0.965, 0.97, 0.985], 0.0154);
  return rgb(...mix(control, digits, 0.035).map(v => v * 0.86 ** 2));
}
for (const ticks of [7, 0x80000007, 0xfffffff1]) {
  fixtures.push({ ...cards(1, ticks, 0, 0, false, false), tolerance: 1,
    expected: (x, y) => microCard(x, y, ticks) });
}
const shiftedField = cards(1, 0x80000007, 0, 0, false, false).records[0];
shiftedField[19] = 1;
fixtures.push({
  name: 'clipped card field in a translated space', tolerance: 1,
  records: [record(15, [5, 6, 0, 0], null, { clip: [8, 9, 55, 43] }), shiftedField],
  expected: (x, y) => x >= 8 && x < 55 && y >= 9 && y < 43 ? microCard(x - 5, y - 6, 0x80000007) : black,
});

export { bend, boundary, brushes, edgePaint, gradient, ink, linear, over, pixel, points };
export { width, height, red, green, white, full, record, curve, cards, controls, fixtures, opaque };
