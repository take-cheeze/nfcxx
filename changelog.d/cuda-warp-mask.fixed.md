- CUDA: a warp shuffle or vote uses the mask it is given (it was always the whole warp), `#pragma unroll` on a loop that is
  the body of an `if` without braces applies to that loop, and a function called only from inlined functions is emitted.
