- Path B on x86-64: the plain operations on 16-byte GNU vectors of integers (`+ - & | ^ ~`, `== !=`, signed `< > <= >=`) are
  SSE2 instructions on vectors in registers, not calls of helpers through memory (`tools/pathb-cg/vval.cpp`,
  `docs/notes/pathb-vectors.md`). scept:re's benchmark: 318 us an iteration before, 20.5 us now (the gcc backend 25 us).
