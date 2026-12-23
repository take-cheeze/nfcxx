- `scripts/pathb-ir-flat.rb --inline`: the Path B inliner on flat arrays, with the output of `scripts/pathb-ir-opt.rb`, byte for byte.
  On a 34 MB module, pruning and inlining take 3.0 s instead of 12.3 s compiled by mrbbc, and 7.7 s instead of 19.5 s under CRuby. Built
  with 4-byte values and `-DMRBBC_GC_GROWTH_PERCENT=50` it takes 3.3 s and 277 MB, where the nested form takes 2.5 GB. A trial: the driver does not use it.
