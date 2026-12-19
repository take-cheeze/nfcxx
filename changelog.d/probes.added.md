- `tools/probes/probe.rb`: contrastive A/B probes (dependence depth, cross-unit scheduling, unequal chains, spill against
  rematerialization, load placement, false dependence on a merging destination) timed on the host and modeled by
  `llvm-mca`, after PAIR-V (arXiv:2612.23059); `docs/notes/probes.md`, `tests/probes/run.sh`.
- `tools/probes/probe.rb --compile`: scans the asm a compiler emits for the two forms the probes measured as slow (associative
  chains deeper than a tree, merging conversions into an unzeroed register); `tools/probes/asmscan.rb`.
- `tools/probes --compile` reads `objdump` of the object (nfcxx has no `-S`); a scan of Path B output found that QBE's amd64
  emission never zeroes the destination of `cvtsi2ss/sd` (gcc always, clang mostly does), about 2x on a hot int-to-float loop;
  `tools/probes/cases/fill-ab.sh` reproduces it. Measured only; no QBE change.
- `docs/notes/qbe-upstream/0001-...patch` (take-cheeze/qbe, not applied to the submodule): `xorps` before `cvtsi2ss/sd`, `cvtss2sd`,
  `cvtsd2ss` in the amd64 emitter; a hot int-to-float loop 0.95 s to 0.46 s, `make check` in 3rd/qbe and `tests/run.sh` unchanged.
