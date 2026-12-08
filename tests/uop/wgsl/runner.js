// Runs one WGSL case (a CASE object, written by tests/uop/test_wgsl.cpp) on WebGPU and compares the result with the
// interpreter's. Shared by run.html (Chrome) and run_deno.js (Deno). Returns a line that starts with PASS or FAIL.
//
// CASE: {source, buffers: [{name, count, input, type}], kernels: [{entry, out, count, bindings}], output, inputs: {name:
// values}, expected: values, rtol, atol}. type is the WGSL element type: f32, i32 or u32 (a Bool, 0 or 1). Integer and Bool
// results must match exactly. A float result must be the same NaN or infinity, or within atol + rtol * |expected| of it.
// One adapter and device for all the cases of a page or process; each case frees its buffers.
let runnerDevice = null;
async function runCase(C, gpu) {
  if (!gpu) return 'FAIL no WebGPU (navigator.gpu)';
  if (!runnerDevice) {
    const adapter = await gpu.requestAdapter();
    if (!adapter) return 'FAIL no WebGPU adapter';
    runnerDevice = { adapter, device: await adapter.requestDevice() };
  }
  const { adapter, device } = runnerDevice;
  const errors = [];
  const onError = (e) => errors.push(e.error.message);
  device.addEventListener('uncapturederror', onError);
  const made = [];
  try {
    return await runOne(C, adapter, device, errors, made);
  } finally {
    device.removeEventListener('uncapturederror', onError);
    for (const b of made) b.destroy();
  }
}

async function runOne(C, adapter, device, errors, made) {

  const module = device.createShaderModule({ code: C.source });
  const info = await module.getCompilationInfo();
  const wgslErrors = info.messages.filter((m) => m.type === 'error').map((m) => m.message);
  if (wgslErrors.length) return 'FAIL WGSL: ' + wgslErrors.join('; ');

  const typed = { f32: Float32Array, i32: Int32Array, u32: Uint32Array, undefined: Float32Array };  // no type: f32 (older cases)
  const U = GPUBufferUsage;
  const bufs = C.buffers.map((b) => device.createBuffer({ size: Math.max(4, b.count * 4), usage: U.STORAGE | U.COPY_SRC | U.COPY_DST }));
  made.push(...bufs);
  C.buffers.forEach((b, i) => {
    if (b.input) device.queue.writeBuffer(bufs[i], 0, new typed[b.type](C.inputs[b.name]));
  });
  const outBuf = C.buffers[C.output];
  const size = outBuf.count * 4;
  const readback = device.createBuffer({ size, usage: U.MAP_READ | U.COPY_DST });
  made.push(readback);
  device.pushErrorScope('validation');
  const enc = device.createCommandEncoder();
  // One pass per kernel, in order: a pass sees the writes of the passes before it. Each pipeline has its own layout (auto:
  // the bindings its entry uses), and each kernel binds only its own buffers.
  for (const k of C.kernels) {
    const pipeline = device.createComputePipeline({ layout: 'auto', compute: { module, entryPoint: k.entry } });
    const bindGroup = device.createBindGroup({
      layout: pipeline.getBindGroupLayout(0),
      entries: k.bindings.map((i) => ({ binding: i, resource: { buffer: bufs[i] } })),
    });
    const pass = enc.beginComputePass();
    pass.setPipeline(pipeline);
    pass.setBindGroup(0, bindGroup);
    pass.dispatchWorkgroups(Math.ceil(k.count / 64));
    pass.end();
  }
  enc.copyBufferToBuffer(bufs[C.output], 0, readback, 0, size);
  device.queue.submit([enc.finish()]);
  const scopeErr = await device.popErrorScope();
  if (scopeErr) return 'FAIL validation: ' + scopeErr.message;
  await readback.mapAsync(GPUMapMode.READ);
  const got = new typed[outBuf.type](readback.getMappedRange().slice(0));
  readback.unmap();
  if (errors.length) return 'FAIL uncaptured: ' + errors.join('; ');
  if (got.length !== C.expected.length) return 'FAIL length ' + got.length + ' != ' + C.expected.length;

  const isFloat = (outBuf.type ?? 'f32') === 'f32';
  const rtol = C.rtol ?? 1e-6, atol = C.atol ?? 0;
  let maxErr = 0, exact = 0;
  const bad = [];
  C.expected.forEach((printed, i) => {
    // A float is printed with 9 digits: enough to name a float32, but it parses to a nearby double, so compare with the
    // float32 it names.
    const want = isFloat ? Math.fround(printed) : printed;
    const g = got[i];
    let ok;
    if (!isFloat || !Number.isFinite(want)) ok = Object.is(g, want) || (Number.isNaN(g) && Number.isNaN(want));
    else {
      const d = Math.abs(g - want);
      ok = d <= atol + rtol * Math.abs(want);
      if (d > maxErr) maxErr = d;
    }
    if (Object.is(g, want) || g === want) exact++;
    if (!ok) bad.push(i + ': got ' + g + ' want ' + want);
  });
  if (bad.length) return 'FAIL mismatch ' + bad.slice(0, 5).join('; ') + (bad.length > 5 ? ' (' + bad.length + ' in all)' : '');
  return 'PASS n=' + got.length + ' exact=' + exact + ' maxabs=' + maxErr.toExponential(3) + ' kernels=' + C.kernels.length +
    ' adapter=' + (adapter.info ? adapter.info.vendor + '/' + adapter.info.architecture : 'unknown');
}

if (typeof module !== 'undefined') module.exports = { runCase };
