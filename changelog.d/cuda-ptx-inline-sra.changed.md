- CUDA device code: the PTX emitter keeps more of a function's local objects in registers. A `half2` read both whole and
  by halves is a pair of 16-bit registers, a struct passed by value to an inlined function that only reads it stays in its
  caller's registers, a temporary that only copies move has registers, an `if` on a comparison of constants compiles the
  branch it takes (and a `?:` of two struct lvalues under it is the one it picks), and a copy between registers and
  memory uses `.local` or `.shared` where the address is known to be one. A big helper called at two places stays a call
  only when both calls are on code the emitter compiles. llama.cpp's `flash_attn_tile` kernel for a head size of 256 (2
  columns) is 9.9K SASS instructions, from 23.8K, and ptxas takes 3 s instead of 5.5 s.
