import { execFileSync, spawn } from 'node:child_process';
import { createInterface } from 'node:readline';
import { readFile } from 'node:fs/promises';
import { join } from 'node:path';

// Hirsel owns watching, dependencies, caching and publication. Keep the emitted
// receipt next to the exact file we read. A newer save can already be on disk.
export function watchShader(dir, name, output) {
  const plan = name + '.gpu.json';
  const child = spawn(process.env.HIRSEL || 'hirsel', ['dev', '.', '--gpu', plan, '-o', output, '--json'],
    { cwd: dir, stdio: ['ignore', 'pipe', 'inherit'] });
  const reader = createInterface({ input: child.stdout });
  const lines = reader[Symbol.asyncIterator]();
  let failure;
  child.once('error', error => { failure = error; reader.close(); });
  const exit = new Promise(resolve => child.once('close', resolve));
  return {
    async read() {
      const { done, value } = await lines.next();
      if (done) throw failure ?? Error(plan + ' watcher exited with status ' + await exit);
      const event = JSON.parse(value);
      if (event.subject?.gpu !== plan || !['published', 'failed'].includes(event.payload?.state)) {
        throw Error('Unexpected compiler event for ' + plan + ': ' + value);
      }
      return event;
    },
    bytes: () => readFile(join(dir, output)),
    async stop() {
      if (child.exitCode === null && child.signalCode === null && child.pid) {
        if (process.platform !== 'win32') {
          const owner = execFileSync('ps', ['-o', 'comm=', '-p', String(child.pid)], { encoding: 'utf8' }).trim();
          if (owner.split('/').at(-1) !== 'hirsel') throw Error('Unexpected GPU watcher process');
        }
        child.kill('SIGINT');
      }
      await exit;
    },
  };
}
