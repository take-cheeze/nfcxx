- mrbbc `VEC_LOOPS`: an index may be the counter and a constant (`a[i + 1]`, `a[i - 1]`, `s.getbyte(i + 2)`), so
  differences and stencils run in the chunks the vectorizer takes. A loop that reads below a store of the same Array
  (`a[i] = a[i - 1] + 1`) is left alone, and of two registers the guard tests that they hold two Arrays.
  `c[i] = a[i - 1] + a[i] * 2 + a[i + 1]` over 4,094 items: 2.48 s to 0.20 s.
