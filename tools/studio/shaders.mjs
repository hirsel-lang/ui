import { access, mkdir, mkdtemp, readFile, rm, writeFile } from 'node:fs/promises';
import { extname, join, relative } from 'node:path';
import { fileURLToPath } from 'node:url';
import { createHash } from 'node:crypto';
import { readTrace, perfetto } from './timing.mjs';
import { watchShader } from '../../ui_host_web/watch-shaders.mjs';
import { mixedSource } from '../../ui_host_web/web/shader.js';

const root = fileURLToPath(new URL('../../', import.meta.url));
const passes = ['scene', 'opaque', 'post'];
const origin = 'https://workbench.test.invalid/';
const types = { '.js': 'text/javascript', '.html': 'text/html', '.json': 'application/json',
  '.ttf': 'font/ttf', '.wasm': 'application/wasm' };

// Shared helper results can arrive in any order. Never expose half a change, even to
// a canvas being recreated after device loss. Stage one product per pass.
export function shaderFiles(cancel, unchanged) {
  const staged = {};
  let active, candidate;
  function invalidate() {
    if (!candidate) return;
    candidate = null;
    cancel?.();
  }
  return {
    read(name) { return (candidate ?? active)?.files[name].data; },
    finish(edits, success) {
      if (!candidate || candidate.edits !== edits) return false;
      if (success) active = candidate;
      candidate = null;
      return true;
    },
    accept(name, event, data) {
      if (event.payload.state === 'failed' ||
          createHash('sha256').update(data).digest('hex') !== event.payload.sha256) {
        delete staged[name];
        return invalidate();
      }
      const { inputs, edition } = JSON.parse(data);
      if (edition !== event.payload.edition) throw Error('Wrong edition for ' + name);
      staged[name] = { inputs, data, event };
      if (passes.some(p => !staged[p]) || mixedSource(staged)) return invalidate();
      const current = candidate ?? active;
      if (current && passes.every(p => {
        const { sha256, compiler } = staged[p].event.payload;
        const prior = current.edits[p].payload;
        return prior.sha256 === sha256 && prior.compiler === compiler;
      })) {
        if (!candidate) unchanged?.();
        return;
      }
      const edits = Object.fromEntries(passes.map(p => [p, staged[p].event]));
      candidate = { files: { ...staged }, edits };
      return edits;
    },
  };
}

// Scalar columns come from the captured document. The actual file may have
// changed again while the browser was waiting for this event.
export function shaderFailure({ error, diagnostics }) {
  const { primary, secondary, message } = diagnostics?.[0] ?? {};
  const view = { message: message || error };
  if (primary?.line_text) {
    const row = Array.from(primary.line_text);
    const start = primary.column - 1;
    const end = primary.line === primary.end_line ? primary.end_column - 1 : row.length;
    view.before = row.slice(0, start).join('');
    view.focus = row.slice(start, end).join('') || '▏';
    view.after = row.slice(end).join('');
  }
  if (secondary?.length) {
    view.notes = secondary.map(({ site, role, label }) =>
      (label || role) + ' · ' + site.module + ':' + site.line + ':' + site.column);
  }
  return view;
}

function displayFailure(issue) {
  const pane = document.querySelector('#shader-fault');
  if (!pane) return;
  pane.replaceChildren();
  if (!issue) return;
  pane.append(issue.message);
  if (issue.focus) {
    const mark = document.createElement('mark');
    mark.textContent = issue.focus;
    pane.append('\n', issue.before, mark, issue.after);
  }
  for (const note of issue.notes ?? []) pane.append('\n', note);
}

// Keep example checks and development under the same file-only origin.
export async function routeBundle(page, dist, files) {
  await page.route('**/*', async route => {
    const url = new URL(route.request().url());
    const path = url.pathname.slice(1) || 'index.html';
    const contentType = types[extname(path)];
    if (url.origin + '/' !== origin || !contentType || !/^[\w./-]+$/.test(path) || path.includes('..')) {
      return route.abort();
    }
    const pass = /^web\/shaders\/(scene|opaque|post)\.json$/.exec(path)?.[1];
    try {
      const body = (pass && files?.read(pass)) ?? await readFile(join(dist, path));
      return route.fulfill({ contentType, body });
    } catch {
      return route.fulfill({ status: 404, body: 'Missing web bundle file ' + path });
    }
  });
  return origin;
}

// A private Playwright page reads the built Workbench locally. No listening
// port and no script in the shipped app need access to the source directory.
export async function connect(page, { member = join(root, 'ui_host_web'),
  dist = join(root, 'examples/workbench_web/dist'), report = console.log, output } = {}) {
  try {
    await access(join(dist, 'sdk/compute.wasm'));
  } catch {
    throw Error('Run ./examples/workbench_web/build.sh before starting the shader preview.');
  }
  let showing = false;
  function show(issue = null) {
    if (!issue && !showing) return;
    showing = !!issue;
    page.evaluate(displayFailure, issue).catch(error => {
      if (!closed) report('renderer', error.message);
    });
  }
  const files = shaderFiles(() => {
    page.evaluate(() => window.studioEdit?.abort()).catch(error => {
      if (!closed) report('renderer', error.message);
    });
  }, () => show());
  const watchers = {};
  const target = join(member, 'target');
  await mkdir(target, { recursive: true });
  const scratch = await mkdtemp(join(target, 'studio-'));
  let closed = false;
  let writing = Promise.resolve();
  function notice(message) {
    if (message.args().length === 2 && message.text().startsWith('WebGPU shader submitted')) {
      message.args()[1].jsonValue().then(
        mark => { if (!closed) report('submitted', mark); },
        error => { if (!closed) report('renderer', error.message); },
      );
    }
  }
  async function close() {
    if (closed) return;
    closed = true;
    page.off('console', notice);
    await Promise.all(Object.values(watchers).map(w => w.stop()));
    await rm(scratch, { recursive: true, force: true });
    await writing;
  }

  async function watch(name) {
    const output = relative(member, join(scratch, name + '.json'));
    const watcher = watchers[name] = watchShader(member, name, output);
    while (!closed) {
      const event = await watcher.read();
      const ok = event.payload.state === 'published';
      const edits = files.accept(name, event, ok && await watcher.bytes());
      if (!ok && !closed) {
        show(shaderFailure(event.payload));
        report('compiler', event.payload.error);
      }
      if (!edits || closed) continue;
      // Do not block subsequent saves on a slow pipeline. The renderer resolves
      // races on the device and verifies every receipt against the downloaded bytes.
      page.evaluate(async edits => {
        const { signal } = window.studioEdit = new AbortController();
        const selected = Promise.withResolvers();
        const ready = await window.reloadShaders(edits, signal, selected.resolve);
        // A prepared program can still be withdrawn before the frame selects it.
        if (!await selected.promise) throw new DOMException('Shader edit withdrawn', 'AbortError');
        return ready;
      }, edits).then(
        ready => {
          if (files.finish(edits, true) && !closed) {
            show();
            report('ready', ready);
          }
        },
        error => {
          if (files.finish(edits, false) && !closed && !error.message.includes('AbortError')) {
            show({ message: error.message });
            report('renderer', error.message);
          }
        },
      );
    }
  }

  try {
    await routeBundle(page, dist, files);
    if (output) {
      await page.exposeFunction('recordShaderTrace', (capture, shaders) => {
        writing = writing.then(async () => {
          const rows = readTrace(JSON.parse(capture));
          const trace = perfetto(rows, shaders);
          await writeFile(output, JSON.stringify(trace));
          report('trace', { output, frames: rows.length, shaders: shaders.length });
        }).catch(error => report('trace error', error.message));
        return writing;
      });
    }
    page.on('console', notice);
    await page.goto(origin + '?shaders=dev');
    const mounted = await page.waitForFunction(() => {
      const status = document.querySelector('#status').textContent;
      const ready = window.reloadShaders && /^(WebGPU|WebGL2) \|/i.test(status);
      return (ready || /^(Stopped|Boot failed)/i.test(status)) && status;
    });
    const text = await mounted.jsonValue();
    await mounted.dispose();
    if (!/^WebGPU/i.test(text)) throw Error('Workbench needs WebGPU. ' + text);
    report('workbench', text);
    const done = Promise.race([
      new Promise(resolve => page.once('close', resolve)),
      ...passes.map(watch),
    ]).finally(close);
    return { done };
  } catch (error) {
    await close();
    throw error;
  }
}

export async function preview(output) {
  const { chromium } = await import('playwright-core');
  const chrome = process.env.STUDIO_CHROME || 'chrome';
  const browser = await chromium.launch({ headless: false, chromiumSandbox: true,
    ...(chrome.includes('/') ? { executablePath: chrome } : { channel: chrome }) });
  try {
    const page = await browser.newPage();
    const connection = await connect(page, { output });
    await connection.done;
  } finally {
    await browser.close();
  }
}
