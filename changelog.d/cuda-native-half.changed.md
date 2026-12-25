- CUDA: operations on `__half` and `__half2` are native f16 instructions instead of conversions to float and back, and the
  halves of a `__half2` move without shifts and masks. `__heq`, `__hne` and `__hmin` are new. InstantGS's playroom trains in
  2.3 s instead of 2.8 s (nvcc: 1.6 s).
