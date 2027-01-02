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

async function recovery(browser, failAt) {
  const page = await browser.newPage({ viewport: { width: 900, height: 640 } });
  try {
    const errors = [];
    page.on('pageerror', e => errors.push(e.message));
    await page.addInitScript(point => {
      const probe = window.probe = { opens: 0, presented: 0 };
      addEventListener('error', e => { probe.error = e.message; });
      const gpu = GPUCanvasContext.prototype;
      const configure = gpu.configure;
      gpu.configure = function (options) {
        configure.call(this, options);
        if (++probe.opens !== 1) return;
        probe.original = this.canvas;
        probe.device = options.device;
        if (point === 'configure') {
          probe.locked = this.canvas.getContext('webgl2') === null;
          throw new DOMException('Failed after acquiring the canvas', 'InvalidStateError');
        }
      };
      const acquire = gpu.getCurrentTexture;
      gpu.getCurrentTexture = function () {
        if (point === 'acquire' && !probe.fault) {
          this.unconfigure();
          try { return acquire.call(this); }
          catch (e) { probe.fault = e.name; throw e; }
        }
        const texture = acquire.call(this);
        if (probe.opens === 2) probe.presented++;
        return texture;
      };
    }, failAt);
    const origin = await routeBundle(page, join(root, 'examples/workbench_web/dist'));
    await page.goto(origin);
    await page.waitForFunction(point => {
      const status = document.querySelector('#status')?.textContent ?? '';
      if (window.probe.error || /^(Stopped|Boot failed|Could not start)/.test(status)) return true;
      return point === 'configure' ? /^WebGL2 \| [1-9]\d* quads/.test(status) : window.probe.presented > 0;
    }, failAt);
    assert.deepEqual(errors, []);
    assert(await colors(page) > 8, 'Recovery left the Workbench blank before any further input');
    const result = await page.evaluate(() => {
      const p = window.probe;
      const canvas = document.querySelector('#canvas');
      const wheel = new WheelEvent('wheel', { deltaY: 1, cancelable: true });
      return {
        status: document.querySelector('#status').textContent,
        opens: p.opens, locked: p.locked, fault: p.fault,
        replacement: canvas !== p.original, connected: canvas.isConnected,
        label: canvas.getAttribute('aria-label'), ownsInput: !canvas.dispatchEvent(wheel),
        replacedDevice: p.opens === 2 && canvas.getContext('webgpu').getConfiguration().device !== p.device,
      };
    });
    console.log('Workbench', failAt, JSON.stringify(result));
    assert(result.connected && result.ownsInput);
    assert.equal(result.label, 'Hirsel Studio');
    if (failAt === 'configure') {
      assert(result.locked && result.replacement);
      assert.equal(result.opens, 1);
      assert.match(result.status, /^WebGL2 \| [1-9]\d* quads/);
    } else {
      assert.equal(result.fault, 'InvalidStateError');
      assert.match(result.status, /^WebGPU \| [1-9]\d* quads/);
      assert(!result.replacement && result.replacedDevice);
      assert.equal(result.opens, 2);
    }
    assert.deepEqual(errors, []);
  } finally {
    await page.close();
  }
}

const browser = await launchWebGpu();
try {
  await recovery(browser, 'configure');
  await recovery(browser, 'acquire');
  for (const example of ['workbench_web', 'chat_web', 'card_field_web']) {
    await check(browser, example, 'WebGPU');
    await check(browser, example, 'WebGL2');
  }
} finally {
  await browser.close();
}
