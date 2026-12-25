- mrbbc: `--gc-split` (`-DMRBBC_GC_SPLIT=1`) works with source positions and with entries written in place (`--no-rt-direct` is
  no longer needed): a call writes four words fewer. A program and a runtime that disagree on it do not link when both keep
  source positions.
