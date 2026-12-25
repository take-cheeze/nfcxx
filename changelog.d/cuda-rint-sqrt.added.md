- Device code can call `rintf`, `nearbyintf`, `truncf` and `sqrt` (of a float or a double), each one correctly rounded instruction, and
  `scripts/nfcxx-cuda` takes `-fmad=false` and `-fmad=true`.
