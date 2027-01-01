- Path B: a test of `a && b` or `a || (b && c)` whose parts are comparisons is compare-and-jump, with no `setcc`
  for each part (`tools/pathb-cg/opt.cpp`, `merge_blocks` and `jumpthread`;
  `tests/pathb-cg/cases/branch-on-joined.ssa`), and a structure that is returned through a copy of a copy is copied
  once (`forward_copies`; `tests/pathb-cg/cases/copy-of-copy.ssa`).
