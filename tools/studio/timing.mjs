// The same decoder feeds Studio, CI summaries and Perfetto. Each row describes
// one attempted frame. Only positive display timestamps count as presentations.
export const phases = ['Event queue', 'Dispatch', 'Update', 'Layout', 'Paint', 'Upload + acquire', 'Encode', 'Presentation'];
export const fields = ['id','inputs','mask','input','poll','dispatch','update','layout','paint','acquire','commit','display','laidOut','painted','reused'];
const metalFields = [...fields, 'scheduled','gpuStart','gpuEnd','kernelStart','kernelEnd',
  'inFlight','acquireStart','refresh','nominal','routing','actions','reconcile','host',
  'longestStart','longestDuration','longestKind','trigger'];
const detailNames = ['Event routing','Actions and focus','Rebuild layout','Host signals'];
const detailKeys = ['routing','actions','reconcile','host'];
const postPhases = ['GPU queue','GPU execution','Display wait'];
const v4Fields = [...metalFields,'mode','transactionReady','presentCallback','presentResult'];
const formats = new Map([
  ['hirsel.frame-trace.v1', fields],
  ['hirsel.frame-trace.v2', metalFields],
  ['hirsel.frame-trace.v3', [...metalFields,'mode']],
  ['hirsel.frame-trace.v4', v4Fields],
  ['hirsel.frame-trace.v5', [...v4Fields,'lastInput','views','glyphs','uploaded','wakeups','peakKib']]
]);
export const presentationNames = ['Unavailable','Standard','Low latency','Live resize'];
export const resultNames = ['No submission','Awaiting callback','Timestamp reported','No presentation time','Not observable'];
export const isTrace = format => formats.has(format);

export function readTrace(trace) {
  if (!isTrace(trace?.format) || !Array.isArray(trace.frames) || !trace.frames.length)
    throw Error('Expected a Hirsel frame trace');
  // A run says how many frames it has. Anything else is the end of a longer history.
  const run = trace.run;
  if (run === undefined ? trace.frames.length > 640 : !Number.isSafeInteger(run) || run < 1 ||
      run > 100_000 || typeof trace.alone !== 'boolean') throw Error('Expected a Hirsel frame trace');
  const latest = run === undefined ? 5_000_000 : 3_600_000_000;
  const names = formats.get(trace.format);
  const metal = names !== fields;
  // The window tells the captures of one process apart. The origin is the uptime at time 0.
  const capture = names.includes('lastInput') ? {window:trace.window, origin:trace.origin} : {};
  if (run !== undefined) {
    const whole = names.includes('lastInput') && trace.frames.length === run &&
      trace.frames.every((row,i) => row?.[0] === i + 1 && row[10] && row[35] !== 1);
    if (!whole) throw Error('This run is not complete');
  }
  if (Object.values(capture).some(n => !Number.isSafeInteger(n) || n < 0)) throw Error('Invalid capture');
  let last = 0, lastInput = 0;
  let presentations = [];
  return trace.frames.map((row, i) => {
    if (!Array.isArray(row) || row.length !== names.length ||
        row.some(n => !Number.isSafeInteger(n) || n < 0) || row[0] <= last ||
        row[1] > 128 || row[2] > 0x7fff || row.slice(3,12).some(t => t > latest) ||
        (metal && (row.slice(15,20).some(t => t > latest) || row[21] > latest ||
          row[28] > latest || row[30] > 4 || row[31] > 2 || row[32] > 3 ||
          (row.length >= 36 && (row[33] > latest || row[34] > latest ||
            row[35] > 4 || (row[11] && row[35] !== 2))) ||
          (row.length === 42 && row[36] < lastInput + row[1]) || (row[31] && i !== trace.frames.length-1))))
      throw Error('Invalid frame sample');
    last = row[0];
    lastInput = row[36] ?? 0;
    const f = Object.fromEntries(names.map((name,j) => [name, row[j]]));
    const stamps = row.slice(3, 12);
    const labels = phases.slice();
    if (f.acquireStart) {
      stamps.splice(6,0,f.acquireStart);
      labels.splice(5,1,'Upload + sync','Get drawable');
    } else if (f.paint && f.commit && !f.acquire) {
      stamps.splice(6,1);
      labels.splice(5,2,'Upload + encode');
    }
    // A machine without a clock takes its input, updates and paints in one step.
    if (f.poll && f.paint && !f.dispatch && !f.update && !f.layout) {
      stamps.splice(2,3);
      labels.splice(1,4,'Step');
    }
    // Never invent a GPU interval, or count an unconfirmed display as complete.
    const gpuTimed = !!(f.commit && f.gpuStart >= f.commit && f.gpuEnd >= f.gpuStart &&
      (!f.display || f.display >= f.gpuEnd));
    if (gpuTimed) {
      stamps.splice(-1,0,f.gpuStart,f.gpuEnd);
      labels.splice(-1,1,...postPhases);
    }
    const intervals = labels.map((name,j) => {
      const start = stamps[j], end = stamps[j + 1];
      return start && end >= start ? {name, start, duration: end - start} : null;
    });
    const latency = f.inputs && f.input && f.commit && f.display >= f.commit && f.commit >= f.input
      ? f.display - f.input : null;
    // Only count older frames with a confirmed future presentation. Missing
    // callbacks cannot distinguish a pending drawable from a discarded one.
    if (metal && f.commit) {
      presentations = presentations.filter(t => t > f.commit);
      f.olderDisplays = presentations.length;
      if (f.display > f.commit) presentations.push(f.display);
    }
    return { ...f, ...capture, ...(run !== undefined && {run, alone:trace.alone}), labels, intervals, latency, gpuTimed };
  });
}

function quantile(values, p) {
  return values[Math.ceil(values.length * p / 100) - 1] ?? null;
}

// Waiting for a drawable is not work.
const submitTime = f => f.commit - f.paint - (f.acquire - f.acquireStart);
export const cpuTime = f => f.paint - f.poll + submitTime(f);

export function summary(frames) {
  const values = frames.map(r => r.latency).filter(n => n !== null).sort((a,b) => a - b);
  const stats = { attempted: frames.length, submitted: frames.filter(r => r.commit).length,
    displayed: frames.filter(r => r.display).length, inputSamples: values.length,
    p50: quantile(values,50), p95: quantile(values,95), p99: quantile(values,99), max: quantile(values,100) };
  if (frames[0]?.trigger !== undefined) {
    const timed = frames.filter(f => f.latency !== null);
    const gpu = timed.filter(f => f.gpuTimed);
    const dist = numbers => {
      numbers.sort((a,b)=>a-b);
      return { samples:numbers.length, p50:quantile(numbers,50), p95:quantile(numbers,95) };
    };
    // A run is timed whether or not anybody touched the window. What the CPU and the GPU took
    // says nothing about when a frame was seen, so only confirmed presentations count there.
    if (frames[0].run !== undefined) {
      const wide = numbers => ({...dist(numbers), p99:quantile(numbers,99), max:quantile(numbers,100)});
      const drawn = frames.filter(f => f.gpuTimed);
      const seen = frames.filter(f => f.display).sort((a,b) => a.display - b.display);
      stats.run = {
        mode: frames[0].alone ? 'each frame alone' : 'pipelined',
        cpu: { app:wide(frames.map(f => f.paint-f.poll)), submit:wide(frames.map(submitTime)),
          total:wide(frames.map(cpuTime)) },
        drawableWait: wide(frames.map(f => f.acquire-f.acquireStart)),
        gpu: { execution:wide(drawn.map(f => f.gpuEnd-f.gpuStart)),
          commitToDone:wide(drawn.map(f => f.gpuEnd-f.commit)) },
        presentation: { gap:wide(seen.slice(1).map((f,i) => f.display-seen[i].display)),
          turnToDisplay:wide(seen.map(f => f.display-f.poll)) }
      };
    }
    stats.metal = {
      inputToCommit: dist(timed.map(f => f.commit-f.input)),
      commitToDisplay: dist(timed.map(f => f.display-f.commit)),
      gpuQueue: dist(gpu.map(f => f.gpuStart-f.commit)),
      gpuExecution: dist(gpu.map(f => f.gpuEnd-f.gpuStart)),
      displayWait: dist(gpu.map(f => f.display-f.gpuEnd)),
      refreshInterval: dist(timed.map(f => f.refresh).filter(Boolean)),
      peakCommands: Math.max(0,...timed.map(f => f.inFlight)),
      peakOlderDisplays: Math.max(0,...timed.map(f => f.olderDisplays)),
    };
    if (frames[0].mode !== undefined) {
      stats.presentation = {};
      for (const f of timed) {
        const label = presentationNames[f.mode];
        stats.presentation[label] = (stats.presentation[label] || 0) + 1;
      }
    }
    if (frames[0].presentResult !== undefined) {
      stats.results = Object.fromEntries(resultNames.map((name,i) =>
        [name,frames.filter(f => f.presentResult === i).length]));
      stats.metal.transactionWait = dist(frames.filter(f => f.commit && f.transactionReady >= f.commit)
        .map(f => f.transactionReady-f.commit));
    }
    if (frames[0].wakeups !== undefined) {
      const total = key => frames.reduce((n,f) => n + f[key], 0);
      stats.work = {viewCalls:total('views'), shapedGlyphs:total('glyphs'), uploadedBytes:total('uploaded'),
        wakeups:total('wakeups'), peakKib:frames.at(-1).peakKib};
    }
    const f = frames.find(r => r.trigger);
    if (f) stats.hitch = { frame:f.id, crossedBy:f.trigger === 1 ? 'CPU' : 'display',
      longestDispatchStep:detailNames[f.longestKind-1] ?? null, duration:f.longestDuration };
  }
  return stats;
}

export function perfetto(frames, shaders = []) {
  // Perfetto requires non-overlapping complete events on a single thread.
  // A new frame can be in flight while an earlier drawable awaits display.
  // With a known origin the times are uptimes, so captures of two windows line up.
  const {window:pid = 1, origin = 0} = frames[0] ?? {};
  const traceEvents = [{ name:'process_name', ph:'M', pid, tid:0, ts:0,
    args:{name:'Hirsel · Frame trace'} }];
  const tracks = new Map();
  let nextTid = 1;
  function interval(group, name, start, duration, frame, extra) {
    if (!tracks.has(group)) tracks.set(group, []);
    const lanes = tracks.get(group);
    let lane = lanes.find(l => l.free <= start);
    if (!lane) {
      lane = { tid:nextTid++ };
      lanes.push(lane);
      const label = group + (lanes.length > 1 ? ' ' + lanes.length : '');
      traceEvents.push({name:'thread_name', ph:'M', pid, tid:lane.tid, ts:0, args:{name:label}});
    }
    lane.free = start + duration;
    const args = {frame:frame.id, inputs:frame.inputs, input_mask:frame.mask, layout:frame.laidOut,
      paint:frame.painted, reused:frame.reused};
    if (frame.trigger !== undefined) {
      Object.assign(args, {commands_in_flight:frame.inFlight, older_displays:frame.olderDisplays,
        refresh_us:frame.refresh, nominal_us:frame.nominal, trigger:frame.trigger});
      if (frame.mode) args.presentation = presentationNames[frame.mode];
      if (frame.presentResult !== undefined) args.present_result = resultNames[frame.presentResult];
      if (frame.wakeups !== undefined) Object.assign(args, {last_input:frame.lastInput, view_calls:frame.views,
        shaped_glyphs:frame.glyphs, uploaded_bytes:frame.uploaded, wakeups:frame.wakeups, peak_kib:frame.peakKib});
      if (name === 'Dispatch') detailKeys.forEach(key => args[key+'_us'] = frame[key]);
    }
    if (extra) Object.assign(args, extra);
    traceEvents.push({name, cat:'hirsel', pid, tid:lane.tid,
      ph:'X', ts:origin + start, dur:duration, args});
  }
  for (const f of frames) {
    if (f.latency !== null) interval('Input to display', 'Frame ' + f.id, f.input, f.latency, f);
    for (const phase of f.intervals) {
      if (!phase) continue;
      const group = phase.name === 'Event queue' || phase.name === 'Presentation' ||
        postPhases.includes(phase.name) ? phase.name : 'UI thread';
      interval(group, phase.name, phase.start, phase.duration, f);
    }
    if (f.commit && f.transactionReady >= f.commit)
      interval('Resize transaction','Wait until scheduled',f.commit,f.transactionReady-f.commit,f);
    if (f.presentCallback)
      interval('Presentation callback',f.presentResult === 3 ? 'No presentation time' : 'Presentation callback',
        f.presentCallback,0,f);
    if (f.scheduled && f.scheduled >= f.commit)
      interval('Command scheduling', 'Scheduled callback', f.scheduled, 0, f);
    if (f.kernelStart && f.kernelEnd >= f.kernelStart)
      interval('GPU driver', 'Kernel scheduling', f.kernelStart, f.kernelEnd-f.kernelStart, f);
    if (f.longestKind && f.longestStart && f.longestDuration && f.longestStart + f.longestDuration <= f.dispatch)
      interval('Longest dispatch step', detailNames[f.longestKind-1], f.longestStart, f.longestDuration, f);
    if (f.trigger) {
      const start = f.input || f.poll;
      const end = f.trigger === 2 ? f.display : f.commit || f.acquire || f.acquireStart;
      if (start && end >= start)
        interval('Hitches', f.trigger === 1 ? 'CPU hitch' : 'Display hitch', start, end-start, f);
    }
  }
  if (shaders.length) {
    const byId = new Map(frames.map(f => [f.id, f]));
    const seen = new Set();
    for (const edit of shaders) {
      const f = byId.get(edit.frame);
      const { pass, generation, submission, edition, build, changed, rebuilt } = edit;
      const submit = generation + '/' + submission;
      const key = pass + '/' + submit;
      const stamps = [edit.requestedUs, edit.compilingUs, edit.readyUs, edit.submittedUs];
      if (!f?.commit || f.window !== edit.window || f.origin + f.commit !== edit.submittedUs ||
          !['scene', 'opaque', 'post'].includes(pass) || !Number.isSafeInteger(generation) || generation < 1 ||
          !Number.isSafeInteger(submission) || submission < 1 || seen.has(key) ||
          stamps.some((t, i) => !Number.isSafeInteger(t) || t < 0 || (i && t < stamps[i - 1]))) {
        throw Error('Shader submission does not match the captured frame');
      }
      seen.add(key);
      const args = { pass, generation, submission, edition, interface: edit.interface,
        changed: changed.join(', '), rebuilt: rebuilt.join(', ') };
      // The compiler reports durations on another clock. Only browser times are slices.
      if (build) {
        Object.assign(args, { artifact: build.artifact, compiler: build.compiler,
          compiler_origin: build.origin, compiler_ns: build.elapsedNs });
        for (const [phase, ns] of Object.entries(build.phasesNs)) args[phase + '_ns'] = ns;
      }
      const use = edit.restored ? 'Restore pipelines' : rebuilt.length ? 'Build pipelines' : 'Reuse pipelines';
      const labels = ['Fetch and validate', use, 'First use'];
      labels.forEach((name, i) => {
        if (i === 2 && edit.traffic) {
          const t = edit.traffic;
          const traffic = {
            gpu_buffer_writes: t.writes, gpu_scene_changed_bytes: t.changedBytes,
            gpu_scene_full_bytes: t.fullBytes, gpu_scene_growth_bytes: t.growthBytes,
            gpu_scene_uniform_bytes: t.sceneUniformBytes, gpu_post_uniform_bytes: t.postUniformBytes,
            gpu_texture_copies: t.copies, gpu_panel_copy_bytes: t.panelCopyBytes, gpu_canvas_copy_bytes: t.canvasCopyBytes,
          };
          if (seen.has(submit) || Object.values(traffic).some(n => !Number.isSafeInteger(n) || n < 0))
            throw Error('Invalid or duplicate WebGPU submission traffic');
          seen.add(submit);
          Object.assign(args, traffic);
        }
        interval('WebGPU ' + pass, name, stamps[i] - origin, stamps[i + 1] - stamps[i], f, args);
      });
    }
  }
  return {displayTimeUnit:'ms', traceEvents};
}
