- mrbbc: fibers under Emscripten, switched with JSPI (`-DMRBBC_FIBER_JSPI=1`, with `mrbrt_jspi.js` and
  `mrbrt_jspi_pre.js`; the code that resumes a fiber runs under a promising export) or with Asyncify
  (`-DMRBBC_FIBER_ASYNCIFY=1 -sASYNCIFY`). `tests/mrbbc/runtime/fiber_wasm.sh` runs `fiber_test` under node with both.
