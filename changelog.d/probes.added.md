- `tools/probes/probe.rb`: contrastive A/B probes (dependence depth, cross-unit scheduling, unequal chains, spill against
  rematerialization, load placement, false dependence on a merging destination) timed on the host and modeled by
  `llvm-mca`, after PAIR-V (arXiv:2612.23059); `docs/notes/probes.md`, `tests/probes/run.sh`.
- `tools/probes/probe.rb --compile`: scans the asm a compiler emits for the two forms the probes measured as slow (associative
  chains deeper than a tree, merging conversions into an unzeroed register); `tools/probes/asmscan.rb`.
- `tools/probes --compile` reads `objdump` of the object (nfcxx has no `-S`); a scan of Path B output found that QBE's amd64
  emission never zeroes the destination of `cvtsi2ss/sd` (gcc always, clang mostly does), about 2x on a hot int-to-float loop;
  `tools/probes/cases/fill-ab.sh` reproduces it. Measured only; no QBE change.
