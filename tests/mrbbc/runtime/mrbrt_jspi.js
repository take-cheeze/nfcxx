// mrbrt.c's fibers under Emscripten with JSPI (-DMRBBC_FIBER_JSPI=1): link with --js-library mrbrt_jspi.js and
// --pre-js mrbrt_jspi_pre.js, and export _mrbbc_jspi_fiber_start. A switch is an import JSPI suspends: it keeps its
// stack's resume (the resolve of the promise it suspends on) and resumes the target, or starts a fiber not started yet
// through the promising export mrbbc_jspi_fiber_start. The code that resumes a fiber must itself run under a promising
// export (mrbbcJspiPromising). Without JSPI in the browser, mrbbc_jspi_available is 0 and Fiber.new raises.
addToLibrary({
  $MRBBC_JSPI: {resume: new Map(), start: null},
  mrbbc_jspi_available__deps: ['$MRBBC_JSPI'],
  mrbbc_jspi_available: () => (Module['mrbbcJspi'] ? 1 : 0),
  mrbbc_jspi_switch__deps: ['$MRBBC_JSPI'],
  mrbbc_jspi_switch: (from, to) => new Promise((resolve) => {
    MRBBC_JSPI.resume.set(from, resolve);
    const r = MRBBC_JSPI.resume.get(to);
    if (r) {
      MRBBC_JSPI.resume.delete(to);
      r();
    } else {
      MRBBC_JSPI.start ||= WebAssembly.promising(wasmExports['mrbbc_jspi_fiber_start']);
      wasmExports['_emscripten_stack_restore'](wasmExports['mrbbc_jspi_fiber_limits'](to));
      MRBBC_JSPI.start(to).catch((e) => err(`mrbbc: a fiber's stack failed: ${e}`));
    }
    // the stack that called this suspends now: the root's stack pointer and limits until the next resume
    wasmExports['_emscripten_stack_restore'](wasmExports['mrbbc_jspi_root_rest']());
  }),
  // the limits STACK_OVERFLOW_CHECK=2's checks read are Binaryen's copies of emscripten_stack_set_limits's
#if STACK_OVERFLOW_CHECK >= 2
  mrbbc_jspi_limits__deps: ['$setStackLimits'],
  mrbbc_jspi_limits: () => setStackLimits(),
#else
  mrbbc_jspi_limits: () => {},
#endif
  mrbbc_jspi_forget__deps: ['$MRBBC_JSPI'],
  mrbbc_jspi_forget: (c) => MRBBC_JSPI.resume.delete(c),
  mrbbc_jspi_finish__deps: ['$MRBBC_JSPI'],
  mrbbc_jspi_finish: (to) => {
    const r = MRBBC_JSPI.resume.get(to);
    MRBBC_JSPI.resume.delete(to);
    r();
  },
});
