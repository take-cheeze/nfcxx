- `nfcc` and `nfcxx` vectorize for AVX2 on Path B with `-mavx2`, `-march=native` and the `-march=` names that have it, and take `-fno-math-errno`, `-mprefer-vector-width=128` and
  `-fopt-info-vec`, `-fopt-info-vec-missed` and `-fopt-info-vec-all`, which say why a loop stays scalar (`docs/notes/pathb-cg.md`, "Options").
- Path B's loop vectorizer uses lanes of 8 and 16 bits for the arithmetic of pixels, and takes clamps, rounding shifts, divisions by constants, `sqrtf`, `fminf` and `fmaxf`: image
  filters are 1.6 to 10 times faster.
