- mrbbc `VEC_LOOPS`: `>>` and `<<` by a constant of 0 to 30 run in the chunks (a left shift is tested by shifting
  back; one that would make a Bignum is left to the loop's own code). `c[i] = (a[i] + b[i]) >> 1` over 4,096 items:
  1.60 s to 0.13 s.
