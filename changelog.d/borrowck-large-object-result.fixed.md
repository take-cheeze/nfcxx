- `-fborrowck` no longer takes minutes over a function that returns a `char *` from what a large object owns. The search for its summary
  tried each byte of the object as what the result points to, though the first run had shown that it is none of them.
  `tools/pathb-jit/jit.cpp` is checked in 4 s instead of 50 s.
