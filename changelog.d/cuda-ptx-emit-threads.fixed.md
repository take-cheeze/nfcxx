- The CUDA PTX emitter compiles a file's functions on threads (`NFCXX_EMIT_JOBS`, default 4), with the same output for
  any count, and no longer parses a callee again for each caller after compiling it: the emit of llama.cpp's
  `fattn-tile-instance-dkq256-dv256.cu` takes 26 s on 8 threads, from 182 s.
