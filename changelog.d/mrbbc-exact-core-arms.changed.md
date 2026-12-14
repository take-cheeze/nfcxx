- mrbbc: `push` and `<<` on a receiver the lowering proves is an Array literal call the builtin push directly, with no class
  test. A program that defines `push` anywhere keeps the dispatch. Outputs are unchanged.
