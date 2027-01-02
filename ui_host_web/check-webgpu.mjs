import { createRequire } from 'node:module';

const { chromium } = createRequire(new URL('../tools/studio/package.json', import.meta.url))('playwright-core');
const mode = process.env.STUDIO_WEBGPU ?? 'swiftshader';

export async function launchWebGpu() {
  const chrome = process.env.STUDIO_CHROME || 'chrome';
  if (!['swiftshader', 'hardware'].includes(mode)) throw Error('STUDIO_WEBGPU must be swiftshader or hardware');
  const hardware = mode === 'hardware';
  const args = ['--enable-unsafe-webgpu'];
  if (hardware) {
    // Chromium exposes Dawn's device type, backend and driver in developer mode.
    args.push('--enable-webgpu-developer-features', '--disable-software-rasterizer');
    if (process.platform === 'linux') {
      args.push('--enable-features=Vulkan', '--use-vulkan=native', '--use-angle=vulkan');
    }
  } else {
    args.push('--enable-unsafe-swiftshader', '--use-vulkan=swiftshader', '--enable-features=Vulkan', '--use-angle=swiftshader');
  }
  return chromium.launch({
    ...(chrome.includes('/') ? { executablePath: chrome } : { channel: chrome }),
    ignoreDefaultArgs: hardware ? ['--enable-unsafe-swiftshader', '--disable-gpu'] : [],
    args,
  });
}

const software = /swiftshader|lavapipe|llvmpipe|software|basic render|warp\b|\bcpu\b/i;

// ANGLE can select a different adapter from Dawn in the same browser.
export async function glRendererInfo(handle) {
  try {
    const name = await handle.evaluate(({ canvas }) => {
      const gl = canvas.getContext('webgl2');
      const ext = gl.getExtension('WEBGL_debug_renderer_info');
      return ext && gl.getParameter(ext.UNMASKED_RENDERER_WEBGL);
    });
    if (!name || (mode === 'hardware' ? software.test(name) : !/swiftshader/i.test(name))) {
      throw Error(`Expected ${mode} WebGL2, got ${name}`);
    }
    return name;
  } finally {
    await handle.dispose();
  }
}

// The handle returned by page.evaluateHandle contains the configured canvas
// and any scalar measurements. A second requestAdapter could choose another GPU.
export async function rendererInfo(handle) {
  try {
    const report = await handle.evaluate(({ canvas, ...measurements }) => {
      const { device } = canvas.getContext('webgpu').getConfiguration();
      const { vendor, architecture, device: id, description, backend, type, driver, isFallbackAdapter } = device.adapterInfo;
      return { ...measurements, vendor, architecture, id, description, backend, type, driver, isFallbackAdapter };
    });
    const { vendor, architecture, id, description, backend, type, driver, isFallbackAdapter } = report;
    const name = [vendor, architecture, id, description, backend, type, driver].join(' ');
    if (mode === 'hardware') {
      if (isFallbackAdapter !== false || !vendor || !backend || !['integrated GPU', 'discrete GPU'].includes(type) ||
          software.test(name)) {
        throw Error(`Expected a physical WebGPU adapter, got ${JSON.stringify(report)}`);
      }
    } else if (!/swiftshader/i.test(name)) {
      throw Error(`Expected SwiftShader, got ${JSON.stringify(report)}`);
    }
    return report;
  } finally {
    await handle.dispose();
  }
}

// Keep raw order for paired analysis. The quantiles use the nearest rank.
export function reportEdits(samples, metrics) {
  console.log('Edit samples', JSON.stringify(samples));
  for (const metric of metrics) {
    const sorted = samples.map(t => t[metric]).sort((a, b) => a - b);
    if (!sorted.length || sorted.some(t => !Number.isFinite(t) || t < 0)) throw Error('Invalid ' + metric);
    const q = p => sorted[Math.ceil(sorted.length * p) - 1];
    console.log(metric, JSON.stringify({ n: sorted.length, p50: q(0.5), p90: q(0.9) }));
  }
}
