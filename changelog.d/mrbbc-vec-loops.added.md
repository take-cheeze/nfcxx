- mrbbc: a counted `while i < n` loop that only reads and stores Arrays at its counter and computes with `+ - * & | ^` on
  small integers (sums into a local too) runs most of its iterations in chunks without tests, before its header
  (`VEC_LOOPS`, `tools/mrbbc/mrb_lower_vec.hpp`; `--no-vec-loops`). The tests of a chunk (item tags, overflow, ranges) are
  gathered in words and read after it, and its stores come in a second loop, so a chunk that fails has changed nothing
  and the loop's own code takes over. The chunks are loops that `pathb-cg -V` vectorizes: `c[i] = a[i] + b[i]` over 4,096
  items is 5 times faster without `-V`, 10 times with it and 15 times with `-V -Y`. The bytes of Strings are taken too
  (`getbyte`, `setbyte`, `bytesize`), computed in 32 bits without tags or tests where the values are bytes and constants:
  `d.setbyte(i, s.getbyte(i) + k)` has 16 bytes a vector and is 100 times faster with `-V` (16 times without).
  `MRBBC_VEC_STATS=1` says which loops are taken.
- mrbbc: `scripts/mrbbc-codegen` passes `-V -Yd` to the code generator (the vectorizer, with AVX2 where the processor has
  it), unless `MRBBC_CODEGEN_FLAGS` is set: to nothing for none, to `-V` for SSE2 alone, to `-V -Y` for AVX2 without a test.
