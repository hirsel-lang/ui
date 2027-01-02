function bindings(device, { vertex, fragment }) {
  if (vertex.fields.length) throw Error('Post vertex stage must have no bindings');
  const required = new Map([
    ['src', 'Texture'], ['taps', 'Sampler'],
    ...['clip_flags', 'mode', 'radius'].map(name => [name, 'u32']),
    ...['bl', 'br', 'clip_b', 'clip_l', 'clip_r', 'clip_t', 'height', 'opacity', 'origin_x',
      'origin_y', 'scale', 'src_h', 'src_w', 'tl', 'tr', 'width', 'x', 'y'].map(name => [name, 'f32']),
  ]);
  const word = Object.create(null);
  for (const [i, field] of fragment.fields.entries()) {
    const [name, type] = field;
    if (field.length !== 2 || !required.has(name) || required.get(name) !== type) {
      throw Error(`Unexpected post binding ${name} (${type}) at word ${i}`);
    }
    word[name] = i;
    required.delete(name);
  }
  if (required.size) throw Error(`Missing post bindings: ${[...required.keys()].join(', ')}`);
  const bytes = fragment.fields.length * Uint32Array.BYTES_PER_ELEMENT;
  const visibility = GPUShaderStage.FRAGMENT;
  const source = device.createBindGroupLayout({
    entries: [
      { binding: word.src, visibility, texture: { sampleType: 'float' } },
      { binding: word.taps, visibility, sampler: { type: 'filtering' } },
    ],
  });
  const params = device.createBindGroupLayout({
    entries: [{ binding: 0, visibility,
      buffer: { type: 'read-only-storage', hasDynamicOffset: true, minBindingSize: bytes } }],
  });
  const layout = device.createPipelineLayout({ bindGroupLayouts: [source, params] });
  return { word, bytes, source, params, layout };
}

export function postShader(format, premulBlend) {
  return {
    bindings,
    pipelines(layout, vertex, fragment) {
      const plan = (label, blend) => ({
        label, layout, vertex, fragment: { ...fragment, targets: [{ format, blend }] },
        primitive: { topology: 'triangle-list' },
      });
      return { replace: plan('post-replace'), blend: plan('post-blend', premulBlend) };
    },
  };
}
