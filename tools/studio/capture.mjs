// PNG output uses the project's own web renderers on an isolated canvas.
// Test code never talks to a real application, OS clipboard or HTTP server.
import { readFile } from 'node:fs/promises';

const WEB = new URL('../../ui_host_web/web/', import.meta.url);
const TYPES = { js: 'text/javascript', json: 'application/json' };

// A Playwright channel, or the path of a Chromium.
const chrome = process.env.STUDIO_CHROME || 'chrome';

export async function createCapture() {
  const { chromium } = await import('playwright-core');
  const browser = await chromium.launch({
    ...(chrome.includes('/') ? { executablePath: chrome } : { channel: chrome }),
    headless: true,
    chromiumSandbox: true,
    args: ['--disable-background-networking', '--enable-gpu', '--no-first-run']
  });
  return captureWithBrowser(browser, 'webgl2');
}

// Tests can supply the same browser and adapter policy as the shader checks.
export async function captureWithBrowser(browser, backend) {
  try {
    const page = await browser.newPage();
    // The page is these files and nothing else: no request leaves the browser.
    await page.route('**/*', async route => {
      const path = new URL(route.request().url()).pathname.slice(1);
      if (!path) return route.fulfill({ contentType: 'text/html', body: '<!doctype html>' });
      if (!/^(shaders\/)?\w+\.(js|json)$/.test(path)) return route.abort();
      return route.fulfill({
        contentType: TYPES[path.split('.')[1]],
        body: await readFile(new URL(path, WEB), 'utf8')
      });
    });
    await page.goto('http://localhost/');
    const surface = await page.evaluateHandle(async backend => {
      const { Scene } = await import('/presenter.js');
      const canvas = document.createElement('canvas');
      const renderer = backend === 'webgpu'
        ? await (await import('/renderer_webgpu.js')).createWebGpuRenderer(canvas, '/shaders')
        : (await import('/renderer_webgl2.js')).createWebGl2Renderer(canvas);
      if (!renderer) throw Error('WebGL2 is not available');
      const bytes = s => Uint8Array.from(atob(s), c => c.charCodeAt(0));
      window.render = ({ view, words }) => {
        canvas.width = Math.round(view.width * view.scale);
        canvas.height = Math.round(view.height * view.scale);
        const scene = new Scene();
        for (const name of ['instances', 'outlines', 'images']) scene[name].write(0, bytes(words[name]));
        scene.view = view;
        renderer.render(scene, canvas.width, canvas.height);
        return canvas.toDataURL('image/png');
      };
      return { canvas };
    }, backend);
    const encode = bytes => Buffer.from(bytes).toString('base64');
    return {
      page,
      surface,
      async render({ frame, outlines, images }) {
        const { width, height, scale, bg_r, bg_g, bg_b } = frame;
        const png = await page.evaluate(p => window.render(p), {
          view: { width, height, scale, bg: [bg_r, bg_g, bg_b] },
          words: { instances: encode(frame.instances_le), outlines: encode(outlines), images: encode(images) },
        });
        if (!png.startsWith('data:image/png;base64,') || png.length < 1024) throw Error('Empty frame capture');
        return png;
      },
      close: () => browser.close()
    };
  } catch (e) {
    await browser.close();
    throw e;
  }
}
