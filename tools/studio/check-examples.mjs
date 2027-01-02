import assert from 'node:assert/strict';
import { readFile } from 'node:fs/promises';
import { join } from 'node:path';
import { fileURLToPath } from 'node:url';
import { launchWebGpu, rendererInfo } from '../../ui_host_web/check-webgpu.mjs';
import { routeBundle } from './shaders.mjs';

const root = fileURLToPath(new URL('../../', import.meta.url));

// A number in the HUD cannot show whether the browser ever painted the scene.
// Count coarse colors in a real capture so font antialiasing can vary by host.
async function colors(page) {
  const shot = await page.locator('#canvas').screenshot();
  return page.evaluate(async png => {
    const bytes = Uint8Array.from(atob(png), c => c.charCodeAt(0));
    const image = await createImageBitmap(new Blob([bytes], { type: 'image/png' }));
    const { width, height } = image;
    const ctx = new OffscreenCanvas(width, height).getContext('2d');
    ctx.drawImage(image, 0, 0);
    image.close();
    const rgba = ctx.getImageData(0, 0, width, height).data;
    const bins = new Set();
    for (let i = 0; i < rgba.length; i += 4) {
      bins.add(((rgba[i] >> 4) << 8) | ((rgba[i + 1] >> 4) << 4) | (rgba[i + 2] >> 4));
    }
    return bins.size;
  }, shot.toString('base64'));
}

async function check(browser, example, backend) {
  const page = await browser.newPage({ viewport: { width: 900, height: 640 } });
  try {
    const errors = [], shaders = [];
    page.on('pageerror', error => errors.push(error.message));
    page.on('response', r => {
      if (!r.ok()) errors.push(r.status() + ' ' + r.url());
      if (r.url().endsWith('.json')) shaders.push(new URL(r.url()).pathname);
    });
    // The Card Field fallback runs without its Store.
    await page.routeWebSocket('**/*', socket => socket.close());
    const dist = join(root, 'examples', example, 'dist');
    for (const name of ['scene.json', 'opaque.json', 'post.json']) {
      const file = join('web/shaders', name);
      assert.deepEqual(await readFile(join(dist, file)), await readFile(join(root, 'ui_host_web', file)));
    }
    const origin = await routeBundle(page, dist);
    await page.goto(origin + (backend === 'WebGL2' ? '?renderer=webgl2' : ''));
    const mounted = await page.waitForFunction(() => {
      const status = (document.querySelector('#status') || document.querySelector('#hud')).textContent;
      return /^(WebGPU |WebGL2 |Stopped|Boot failed|Could not start)/.test(status) && status;
    });
    const text = await mounted.jsonValue();
    await mounted.dispose();
    assert.match(text, new RegExp('^' + backend + ' \\| [1-9]\\d* quads'), example + ' ' + text);
    assert.equal(await page.evaluate(() => 'reloadShaders' in window), false);
    assert.deepEqual(shaders.sort(), backend === 'WebGPU' ?
      ['/web/shaders/opaque.json', '/web/shaders/post.json', '/web/shaders/scene.json'] : []);
    if (backend === 'WebGPU') {
      const handle = await page.evaluateHandle(() => ({ canvas: document.querySelector('#canvas') }));
      console.log('adapter', JSON.stringify(await rendererInfo(handle)));
    }
    const bins = await colors(page);
    assert(bins > 8, example + ' appears blank');
    assert.deepEqual(errors, []);
    console.log(example, text, bins, 'colors');
  } finally {
    await page.close();
  }
}

const browser = await launchWebGpu();
try {
  for (const example of ['workbench_web', 'chat_web', 'card_field_web']) {
    await check(browser, example, 'WebGPU');
    await check(browser, example, 'WebGL2');
  }
} finally {
  await browser.close();
}
