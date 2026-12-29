- Path B on x86-64: the plain operations on 16-byte GNU vectors of integers (`+ - & | ^ ~`, `== !=`, signed `< > <= >=`) are
  SSE2 instructions on vectors in registers, not calls of helpers through memory (`tools/pathb-cg/vval.cpp`,
  `docs/notes/pathb-vectors.md`). A vector that is passed by value, returned or built from one byte is in a register too,
  and is stored whole where it is an argument; "any byte of a mask set" is `pmovmskb`. scept:re's benchmark: 318 us an
  iteration before, 14.3 us now (the gcc backend 24.8 us, clang 12.6 us).
