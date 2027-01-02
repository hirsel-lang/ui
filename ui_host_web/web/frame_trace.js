// The flight recorder of the interaction lab for a page (docs/interaction-lab.md). It keeps the
// rules of hosts/frame_trace.h and writes the same v5 capture. No event payload enters the log.
//
// A page has the times of its input, of the callback that draws and of its own calls. The machine
// has no clock, and no browser tells a page when a frame was on screen or when the GPU drew it, so
// those columns stay 0 and every submitted frame says that its display cannot be observed.

const SLOTS = 640;
const WINDOW_US = 5_000_000;
const HITCH_US = 50_000;
const REFRESH_KEPT_US = 250_000;
const COLUMNS = 42;
const [SEQ, INPUTS, MASK, INPUT, POLL] = [0, 1, 2, 3, 4];
const [PAINT, DRAWN] = [8, 10];
const [LAYOUT_NODES, PAINT_NODES, REUSED_NODES] = [12, 13, 14];
const [REFRESH, TRIGGER, RESULT] = [22, 31, 35];
const [LAST_INPUT, VIEWS, GLYPHS, UPLOADED, WAKEUPS, PEAK_KIB] = [36, 37, 38, 39, 40, 41];
const STAMPS = new Set([INPUT, POLL, PAINT, DRAWN]);
const UNSEEN = 4;

// What each event counts as, by its tag in hosts/PROTOCOL.md. Key releases do not count. A paste
// is the key press that asked for it, which the page never hands over.
const KINDS = {
  EvPointerMove: 1, EvPointerDown: 2, EvPointerUp: 3, EvWheel: 4, EvPointerLeave: 5,
  EvKeyDown: 6, EvPaste: 6, EvResize: 8, EvImePreedit: 13, EvImeCommit: 14,
};

let windows = 0;

// `now` gives milliseconds on the clock of `Event.timeStamp` and of animation frames, which starts
// at `timeOrigin` of the system's.
export function createFrameTrace({ now = () => performance.now(), timeOrigin = performance.timeOrigin, onShader } = {}) {
  const us = (ms) => Math.round(ms * 1000);
  const window = ++windows;
  let rows = [];
  let frozen = [];
  let shaders = [];
  let frames = 0;
  let inputs = 0;
  let wakeups = 0;
  let capturing = false;
  let due = [];
  let row = null;
  let lastFrame = 0;
  let periods = [];

  function write(from, end) {
    const start = Math.max(0, end - WINDOW_US);
    const visible = from.filter((r) => r[POLL] > start || r[TRIGGER]);
    shaders = visible.flatMap(r => r.shaders ?? []);
    const shown = visible.map(r => r.map((v, j) => (STAMPS.has(j) ? (v > start && v <= end ? v - start : 0) : v)));
    if (!shown.length) return '';
    return JSON.stringify({ format: 'hirsel.frame-trace.v5', window, origin: us(timeOrigin) + start, frames: shown });
  }

  return {
    // An event that goes to the machine, before it is merged with one that waits already.
    input(tag, when) {
      const kind = KINDS[tag];
      if (kind && !(kind === 8 && !when)) due.push([kind, when > 0 ? us(when) : 0]);
    },

    // The start of a turn. `frameMs` is the animation frame's own time, and `consecutive` says that
    // the turn before asked for it.
    begin(frameMs, consecutive) {
      const at = us(now());
      row = new Array(COLUMNS).fill(0);
      row[POLL] = at;
      wakeups++;
      for (const [kind, when] of due) {
        if (when && when <= at && (!row[INPUT] || when < row[INPUT])) row[INPUT] = when;
        row[MASK] |= 1 << kind;
        row[INPUTS]++;
        inputs++;
      }
      due = [];
      // A frame that came late is a period of several, so the shortest recent one counts.
      periods = periods.filter(([t]) => at - t < REFRESH_KEPT_US);
      if (consecutive && frameMs > lastFrame) periods.push([at, us(frameMs - lastFrame)]);
      lastFrame = frameMs;
      row[REFRESH] = periods.length ? Math.min(...periods.map(([, us]) => us)) : 0;
    },

    // The machine is done with the turn and drew a new frame.
    painted(work, uploaded, heldBytes) {
      row[PAINT] = us(now());
      row[LAYOUT_NODES] = work.layout_nodes;
      row[PAINT_NODES] = work.painted_nodes;
      row[REUSED_NODES] = work.reused_fragments;
      row[VIEWS] = work.view_calls;
      row[GLYPHS] = work.shaped_glyphs;
      row[UPLOADED] = uploaded;
      row[PEAK_KIB] = Math.ceil(heldBytes / 1024);
    },

    // The browser has the frame's commands, unless `drawn` is false: then it went nowhere.
    submitted(drawn, notices) {
      const at = us(now());
      row[SEQ] = ++frames;
      row[LAST_INPUT] = inputs;
      row[WAKEUPS] = wakeups;
      wakeups = 0;
      if (drawn) {
        row[DRAWN] = at;
        row[RESULT] = UNSEEN;
        if (notices?.length) {
          row.shaders = notices.map(({ requested, compiling, ready, ...info }) => {
            const event = Object.freeze({
              ...info, window, frame: frames,
              requestedUs: us(timeOrigin) + us(requested),
              compilingUs: us(timeOrigin) + us(compiling),
              readyUs: us(timeOrigin) + us(ready),
              submittedUs: us(timeOrigin) + at,
            });
            onShader?.(event);
            return event;
          });
        }
      }
      rows.push(row);
      if (rows.length > SLOTS) rows.shift();
      // The turn after a capture was written down is slow because of it.
      if (!capturing && at > (row[INPUT] || row[POLL]) + HITCH_US) {
        const last = row.slice();
        last[TRIGGER] = 1;
        if (row.shaders) last.shaders = row.shaders;
        frozen = [...rows.slice(0, -1), last];
      }
      capturing = false;
    },

    get shaders() { return shaders; },

    // The last five seconds, or an empty string without a frame in them.
    capture() {
      capturing = true;
      return write(rows, us(now()));
    },

    // The five seconds that led to the last frame over 50 ms, or an empty string without one.
    hitch() {
      capturing = true;
      const last = frozen.at(-1);
      return write(frozen, last ? Math.max(...[...STAMPS].map(j => last[j])) : 0);
    },
  };
}
