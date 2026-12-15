// mrbrt_jspi.js's page side (--pre-js): when the browser has JSPI, the switch import becomes one JSPI suspends
// (Module.mrbbcJspi is then true), and Module.mrbbcJspiPromising(name) gives an export as a promising function (the
// export itself, its result in a promise, where JSPI is missing). The module is instantiated as Emscripten's own code would.
Module['mrbbcJspi'] = typeof WebAssembly.Suspending == 'function' && typeof WebAssembly.promising == 'function';
Module['instantiateWasm'] ??= (imports, done) => {
  if (Module['mrbbcJspi']) {
    const env = imports['env'];
    if (!env['mrbbc_jspi_switch']) err('mrbbc: no mrbbc_jspi_switch import to suspend (fibers will fail)');
    else env['mrbbc_jspi_switch'] = new WebAssembly.Suspending(env['mrbbc_jspi_switch']);
  }
  wasmBinaryFile ??= findWasmBinary();
  instantiateAsync(wasmBinary, wasmBinaryFile, imports).then((r) => done(r['instance'], r['module']));
  return {};
};
Module['mrbbcJspiPromising'] = (name) => {
  const f = wasmExports[name];
  return Module['mrbbcJspi'] ? WebAssembly.promising(f) : (...a) => Promise.resolve(f(...a));
};
