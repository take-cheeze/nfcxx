- csky: `memcpy` of up to 16 constant bytes is inlined and signed division by a constant uses `divs`; both were
  library calls. `NFCXX_CSKY_INLINE` overrides the inliner limits of a unit.
