// Optional browser test: draws the scenes that examples/gpu_diff left in a directory with the
// WebGL2 and WebGPU renderers and compares them with its CPU images.
import { readdir, readFile, writeFile } from 'node:fs/promises';
import { join } from 'node:path';
import { captureWithBrowser } from './capture.mjs';
import { glRendererInfo, launchWebGpu, rendererInfo } from '../../ui_host_web/check-webgpu.mjs';

const dir = process.argv[2] || 'out';
const names = (await readdir(dir)).filter(f => /^gpu_diff.*_scene\.json$/.test(f)).map(f => f.replace('_scene.json', '')).sort();
if (!names.length) throw Error(`No scenes in ${dir}: run examples/gpu_diff first`);

const le = words => Buffer.from(Uint32Array.from(words).buffer);

async function check(backend) {
  const capture = await captureWithBrowser(await launchWebGpu(), backend);
  const lines = [];
  try {
    const describe = backend === 'webgpu' ? rendererInfo : glRendererInfo;
    console.log(backend, await describe(capture.surface));
    for (const name of names) {
      const scene = JSON.parse(await readFile(join(dir, `${name}_scene.json`), 'utf8'));
      const png = await capture.render({
        frame: { ...scene.frame, instances_le: le(scene.instances) }, outlines: le(scene.outlines), images: le(scene.images)
      });
      await writeFile(join(dir, `${name}_${backend}.png`), Buffer.from(png.split(',')[1], 'base64'));
      const brush = name.startsWith('gpu_diff_brush_');
      const models = brush ? ['cpu', 'cpu_unorm8'] : ['cpu'];
      const refs = await Promise.all(models.map(async model =>
        'data:image/png;base64,' + (await readFile(join(dir, `${name}_${model}.png`))).toString('base64')));
      const off = await capture.page.evaluate(async ({ urls, tolerance }) => {
        const [gpu, ...references] = await Promise.all(urls.map(async url => {
          const image = new Image();
          image.src = url;
          await image.decode();
          const c = new OffscreenCanvas(image.width, image.height).getContext('2d');
          c.drawImage(image, 0, 0);
          return c.getImageData(0, 0, image.width, image.height).data;
        }));
        // Compare whole frames. A fixed-point blend unit rounds each
        // incoming fragment to the attachment precision before blending.
        return references.map((cpu, index) => {
          if (cpu.length !== gpu.length) throw Error('The images differ in size');
          let pixels = 0, max = 0;
          for (let i = 0; i < cpu.length; i += 4) {
            let delta = 0;
            for (let k = i; k < i + 4; k++) delta = Math.max(delta, Math.abs(cpu[k] - gpu[k]));
            if (delta > tolerance) pixels++;
            max = Math.max(max, delta);
          }
          return { pixels, of: cpu.length / 4, max, index };
        }).sort((a, b) => a.max - b.max)[0];
      }, { urls: [png, ...refs], tolerance: brush ? 2 : 14 });
      // As in examples/gpu_diff: only the golden scene has a blur, which the CPU sums differently.
      const pass = off.pixels <= (name === 'gpu_diff' ? off.of / 20 : 0);
      lines.push({ pass, text: `${pass ? 'ok  ' : 'FAIL'} ${backend} ${name}: mismatched=${off.pixels}/${off.of} max=${off.max} model=${models[off.index]}` });
    }
  } finally { await capture.close(); }
  return lines;
}

const lines = (await Promise.all(['webgl2', 'webgpu'].map(check))).flat();
for (const { text } of lines) console.log(text);
process.exitCode = lines.every(l => l.pass) ? 0 : 1;
