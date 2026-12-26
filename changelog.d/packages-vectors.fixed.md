- Path B: a vector intrinsic in a file compiled with `-mavx`, `-mavx2` or `-mavx512f` works in a function without a `target` attribute, `nfcc` defines the macros of
  these options (`__AVX__`), and a vector element may have a number that is not a constant.
