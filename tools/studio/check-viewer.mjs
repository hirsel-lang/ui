// Optional browser test. Uses local files with the browser offline.
import { chromium } from 'playwright-core';
import assert from 'node:assert/strict';
import { pathToFileURL, fileURLToPath } from 'node:url';
import { join } from 'node:path';
import { execFileSync } from 'node:child_process';
import { mkdtemp, rm, writeFile } from 'node:fs/promises';
import { tmpdir } from 'node:os';

const root = await mkdtemp(join(tmpdir(), 'hirsel-studio-'));
const item = (name, data) => ({
  name, mimeType:'application/json', buffer:Buffer.from(JSON.stringify(data))
});
const trace = (count, display) => ({
  format:'hirsel.frame-trace.v1',
  frames:Array.from({ length:count }, (_,i) => [i+1,1,64,5,6,7,8,9,10,11,12,display,8,3,7])
});
const run = {
  format:'hirsel.replay.v1', title:'Example',
  scenes:[{ id:'palette', title:'Palette', frames:['a','b','c'].map(action => ({
    action, label:action, nodes:[{label:'Editor', value:'draft', role:4, flags:1, x:1, y:2, w:100, h:20}], pass:true
  })) }]
};
let browser;
try {
  const html = join(root,'index.html');
  const json = join(root,'run.json');
  await writeFile(json, JSON.stringify(run));
  execFileSync(process.execPath, [
    fileURLToPath(new URL('lab.mjs',import.meta.url)), 'report', '--run',json,'--output',html
  ]);
  const chrome = process.env.STUDIO_CHROME || 'chrome';
  browser = await chromium.launch(chrome.includes('/') ? {executablePath:chrome} : {channel:chrome});
  const page = await browser.newPage({offline:true});
  page.setDefaultTimeout(5000);
  const errors = [];
  page.on('pageerror', e => errors.push(e.message));
  await page.goto(pathToFileURL(html).href);
  const el = selector => page.locator(selector);
  const load = data => el('#file').setInputFiles(item('file.json',data));
  await load({...run,title:'Before'});
  await el('#left').waitFor();
  await el('#swap').click();
  await page.keyboard.press('ArrowRight');
  assert.equal(await el('#position').innerText(),'3 / 3');
  await el('#inspector summary').click();
  await el('#filter').fill('editor');
  assert.equal(await el('#nodes tbody tr').count(),1);
  await load({...run, scenes:[{...run.scenes[0], frames:run.scenes[0].frames.slice(1)}]});
  await el('#alert').waitFor();
  assert.match(await el('#alert').innerText(),/no matching checkpoint/);
  await load(trace(2, 10005));
  await el('#pin').click();
  await page.evaluate(data => {
    const clipboardData = new DataTransfer();
    clipboardData.setData('text/plain', JSON.stringify(data));
    document.body.dispatchEvent(new ClipboardEvent('paste',{clipboardData,bubbles:true}));
  }, trace(1, 15005));
  assert.match(await el('#stats').innerText(),/\+5.00 ms/);
  const download = page.waitForEvent('download');
  await el('#export').click();
  assert.equal((await download).suggestedFilename(),'hirsel-perfetto.json');
  await load(trace(640, 0));
  await el('#bars button:nth-child(640)').waitFor({state:'attached'});
  assert.equal(await el('#stats b').nth(1).innerText(),'—');
  assert(await el('#worst').isDisabled());
  await el('#scrub').press('End');
  assert.match(await el('#frameLabel').innerText(),/Frame 640/);
  const metal = trace(2, 20005);
  metal.format = 'hirsel.frame-trace.v2';
  for (const f of metal.frames) f.push(14,20,30,13,16,1,10,8333,8333,1,0,0,0,6,1,1,0);
  const hitch = metal.frames[1];
  hitch.splice(5,7,80006,80007,80008,80009,80010,80011,0);
  hitch.splice(15,5,80015,80020,80030,80013,80016);
  hitch[21] = 80009;
  hitch[24] = 0;
  hitch[26] = hitch[29] = 80000;
  hitch[30] = 3;
  hitch[31] = 1;
  await load(metal);
  await el('#trigger').waitFor();
  assert.match(await el('#metal').innerText(),/CPU hitch/);
  assert.match(await el('#dispatchDetail').innerText(),/Rebuild layout · 80.00 ms/);
  assert.match(await el('#frameLabel').innerText(),/Frame 2 · Display unconfirmed/);
  await el('#worst').click();
  assert.match(await el('#frameLabel').innerText(),/Frame 1/);
  assert.match(await el('#phases').innerText(),/GPU execution/);
  await el('#trigger').click();
  assert.match(await el('#frameLabel').innerText(),/Frame 2/);
  await el('#theme').click();
  for (const width of [1440,900,390,320]) {
    await page.setViewportSize({width,height:820});
    for (const tab of ['#replayTab','#traceTab']) {
      await el(tab).click();
      assert.equal(await page.evaluate(() => document.documentElement.scrollWidth),width);
    }
  }
  // A link from a paired report opens the exact input, even when a
  // different frame triggered the recording.
  const linked = join(root,'linked.html');
  metal.format = 'hirsel.frame-trace.v3';
  metal.frames[0].push(2);
  metal.frames[1].push(3);
  await writeFile(json, JSON.stringify(metal));
  execFileSync(process.execPath, [
    fileURLToPath(new URL('lab.mjs',import.meta.url)), 'report', '--trace',json,'--output',linked
  ]);
  await page.goto(pathToFileURL(linked).href+'#frame=1');
  assert.match(await el('#frameLabel').innerText(),/Frame 1/);
  assert.match(await el('#metal').innerText(),/Low latency/);
  await page.goto(pathToFileURL(linked).href+'#frame=2');
  await el('#frameLabel').getByText(/Frame 2 ·/).waitFor();
  await page.goBack();
  await el('#frameLabel').getByText(/Frame 1 ·/).waitFor();
  await el('#trigger').click();
  assert.match(await el('#metal').innerText(),/Live resize/);
  metal.format = 'hirsel.frame-trace.v4';
  metal.frames[0].push(0,20012,2);
  metal.frames[1].push(80014,110000,3);
  await load(metal);
  await el('#metal').getByText('No presentation time').waitFor();
  assert.match(await el('#metal').innerText(),/Wait until scheduled/);
  assert.match(await el('#metal').innerText(),/Callback after submit/);
  Object.assign(metal,{format:'hirsel.frame-trace.v5',window:1,origin:0});
  metal.frames[0].push(1,1,40,2048,1,51200);
  metal.frames[1].push(2,0,0,128,3,51200);
  await load(metal);
  assert.match(await el('#metal').innerText(),/Wake-ups since the last frame 3/);
  assert.match(await el('#dispatchDetail').innerText(),/\S/);
  // A run is far longer than five seconds and rarely has any input to time.
  const whole = Array.from({length:700}, (_,i) => {
    const f = new Array(42).fill(0), at = 20_000*(i+1), painted = at+(i === 600 ? 8000 : 300);
    [f[0],f[4],f[8],f[21],f[9],f[10],f[35]] = [i+1,at,painted,painted,painted+9000,painted+9100,3];
    return f;
  });
  await load({...metal,run:700,alone:true,frames:whole});
  await el('#timed').getByText('CPU per frame').waitFor();
  assert.equal(await el('#bars button').count(),350);
  assert.match(await el('#frameLabel').innerText(),/Frame 601 · CPU 8.10 ms/);
  assert.equal(await el('#phases i').first().evaluate(e => e.style.marginLeft),'0%');
  assert.match(await el('#timingNote').innerText(),/No frame has a presentation time/);
  assert.deepEqual(errors,[]);
  console.log('Offline Studio viewer passed');
} finally {
  await browser?.close();
  await rm(root,{recursive:true,force:true});
}
