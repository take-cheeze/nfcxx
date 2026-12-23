- Path B: on a Ruby without YJIT, the IR passes of a large unit run as their native helper while its memory fits a sixth of
  what is free (it was used up to 2.5 MiB of IR), else under `scripts/pathb-ir-opt-par.rb` from 4 MiB; the parts of a unit or
  of a `-flto` module run `pathb-ssa-build` as its native helper. The objects are unchanged. `sqlite3.c`: 72 s to about 54 s.
