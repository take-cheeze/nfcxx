// fiber_wasm.sh's runner (--pre-js): main as a promising call, so the JSPI fibers it resumes can suspend; node's
// MRBBC_GC_THRESHOLD is passed on to the module's environment
Module['noInitialRun'] = true;
Module['preRun'] = [() => {
  if (process.env['MRBBC_GC_THRESHOLD']) ENV['MRBBC_GC_THRESHOLD'] = process.env['MRBBC_GC_THRESHOLD'];
}];
Module['onRuntimeInitialized'] = async () => {
  const name = wasmExports['main'] ? 'main' : '__main_argc_argv';
  const main = Module['mrbbcJspiPromising'] ? Module['mrbbcJspiPromising'](name) : async (...a) => wasmExports[name](...a);
  let rc;
  try {
    rc = await main(0, 0);
  } catch (e) {
    console.log(`fiber_wasm: main threw: ${e}`);
    rc = 99;
  }
  process.exitCode = rc;
};
