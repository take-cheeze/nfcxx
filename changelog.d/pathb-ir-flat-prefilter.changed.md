- Path B: the IR passes no longer read the definitions that `--prune-unused` drops (`scripts/pathb-ir-flat.rb`,
  `FlatPrefilter`; `docs/notes/pathb-ir-flat.md`). A unit of a header-only library with 3,675 inline functions, 42 of
  them used, takes 0.73 s there under CRuby, not 1.56 s; the output is the same. `NFCXX_IR_FLAT_PREFILTER=0` turns it off.
