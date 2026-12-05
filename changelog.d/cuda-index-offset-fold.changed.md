- CUDA device code: an `int` index that is a value plus a constant (`x[i + 1]`) becomes an address offset the load takes
  as an immediate, as nvcc does (signed overflow is undefined in CUDA C++; `pathb-ptx-emit --index-fold=off` keeps the
  wrapping sum).
