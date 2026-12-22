// Optional browser test: draws the scenes that examples/gpu_diff left in a directory with the
// WebGL2 and WebGPU renderers and compares them with its CPU images.
import { readdir, readFile, writeFile } from 'node:fs/promises';
import { join } from 'node:path';
import { createCapture } from './capture.mjs';

const dir = process.argv[2] || 'out';
const names = (await readdir(dir)).filter(f => /^gpu_diff.*_scene\.json$/.test(f)).map(f => f.replace('_scene.json', '')).sort();
if (!names.length) throw Error(`No scenes in ${dir}: run examples/gpu_diff first`);

const le = words => Buffer.from(Uint32Array.from(words).buffer);

async function check(backend) {
  const capture = await createCapture({ backend });
  const lines = [];
  try {
    for (const name of names) {
      const scene = JSON.parse(await readFile(join(dir, `${name}_scene.json`), 'utf8'));
      const png = await capture.render({
        frame: { ...scene.frame, instances_le: le(scene.instances) }, outlines: le(scene.outlines), images: le(scene.images)
      });
      await writeFile(join(dir, `${name}_${backend}.png`), Buffer.from(png.split(',')[1], 'base64'));
      const cpu = 'data:image/png;base64,' + (await readFile(join(dir, `${name}_cpu.png`))).toString('base64');
      const off = await capture.page.evaluate(async urls => {
        const [a, b] = await Promise.all(urls.map(async url => {
          const image = new Image();
          image.src = url;
          await image.decode();
          const c = new OffscreenCanvas(image.width, image.height).getContext('2d');
          c.drawImage(image, 0, 0);
          return c.getImageData(0, 0, image.width, image.height).data;
        }));
        if (a.length !== b.length) throw Error('The images differ in size');
        const bad = new Set();
        a.forEach((v, i) => { if (Math.abs(v - b[i]) > 14) bad.add(i >> 2); });
        return { pixels: bad.size, of: a.length / 4 };
      }, [cpu, png]);
      // As in examples/gpu_diff: only the golden scene has a blur, which the CPU sums differently.
      const pass = off.pixels <= (name === 'gpu_diff' ? off.of / 20 : 0);
      lines.push({ pass, text: `${pass ? 'ok  ' : 'FAIL'} ${backend} ${name}: mismatched=${off.pixels}/${off.of}` });
    }
  } finally { await capture.close(); }
  return lines;
}

const lines = (await Promise.all(['webgl2', 'webgpu'].map(check))).flat();
for (const { text } of lines) console.log(text);
process.exitCode = lines.every(l => l.pass) ? 0 : 1;
