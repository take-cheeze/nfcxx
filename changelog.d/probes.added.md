- `tools/probes/probe.rb`: contrastive A/B probes (dependence depth, cross-unit scheduling, unequal chains, spill against
  rematerialization, load placement, false dependence on a merging destination) timed on the host and modeled by
  `llvm-mca`, after PAIR-V (arXiv:2612.23059); `docs/notes/probes.md`, `tests/probes/run.sh`.
- `tools/probes/probe.rb --compile`: scans the asm a compiler emits for the two forms the probes measured as slow (associative
  chains deeper than a tree, merging conversions into an unzeroed register); `tools/probes/asmscan.rb`.
