- `scripts/stdpar-build.rb` runs a C++ program's `std::execution::par_unseq` algorithms (`for_each`, `transform`, `fill`,
  `copy`, `reduce`, `transform_reduce`) on an NVIDIA GPU with HMM, from ordinary source (docs/notes/stdpar.md). The PTX emitter
  also gains the double-precision `fabs`, `floor`, `ceil`, `trunc`, `rint`, `fma`, `fmin` and `fmax` builtins.
