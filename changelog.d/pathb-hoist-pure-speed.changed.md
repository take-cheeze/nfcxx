- Path B: `scripts/pathb-ir-opt.rb` is faster on large modules, from a profile of a `-flto` link. The analysis of `--hoist-pure`
  (on by default) keeps its root sets in Hashes, not Arrays joined at every store and load, reads only the lets and the
  statements that move an address in its fixed point, and gives an opaque function its summary without analysing it; the
  callees the inliner copied everywhere are pruned before the later passes; YJIT is enabled where the Ruby has it. The IR
  written is unchanged. A `-flto` link of five C++ units went from 159 s to 47 s (30 s with YJIT) on the same machine.
