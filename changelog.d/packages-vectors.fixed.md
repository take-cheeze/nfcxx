- Path B: a vector intrinsic in a file compiled with `-mavx`, `-mavx2` or `-mavx512f` works in a function without a `target` attribute, `nfcc` defines the macros of
  these options (`__AVX__`), and a vector element may have a number that is not a constant.
- Path B: the bfloat16 intrinsics (`_mm_cvtneps_pbh`, `_mm_dpbf16_ps`), and `_mm_extract_epi16(v, 9)` in a dead arm, which is an error only where it is reached (xsimd).
