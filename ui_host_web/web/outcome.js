// What a call into the app's machine came to, and the frame limit the app was built with.

const SECTION = 'hirsel.compute.v2';
const SETTING = "wire_bytes under compute in the app's hirsel.hdata";

// The app's `compute.wire_bytes`, from the descriptor in its module's bytes. The section is read in
// place because the SDK keeps its compiled module to itself.
export function wireLimit(wasm) {
  const text = new TextDecoder();
  let at = 8;
  const varint = () => {
    let value = 0;
    for (let scale = 1; ; scale *= 128) {
      const byte = wasm[at++];
      value += (byte & 127) * scale;
      if (byte < 128) return value;
    }
  };
  while (at < wasm.length) {
    const id = wasm[at++];
    const size = varint();
    const end = at + size;
    if (id === 0) {
      const length = varint();
      const name = text.decode(wasm.subarray(at, at + length));
      if (name === SECTION) return JSON.parse(text.decode(wasm.subarray(at + length, end))).descriptor.wireBytes;
    }
    at = end;
  }
  throw new Error(`the module has no ${SECTION} section`);
}

export function unwrapOutcome(label, out, limit) {
  if (out?.tag === 'Returned') return out.value;
  let why;
  if (out?.error?.kind === 'WireLimit') {
    why = `its arguments or result are over the limit of ${limit} bytes: raise ${SETTING}`;
  } else {
    why = out?.causes?.find((cause) => cause.message)?.message
      ?? JSON.stringify(out, (_, value) => (typeof value === 'bigint' ? String(value) : value));
  }
  throw new Error(`${label} failed: ${why}`);
}
