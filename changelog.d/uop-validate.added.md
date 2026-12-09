- Translation validation of the loop optimizations, after PolCert (arXiv 2612.08368; `docs/notes/uop-validate.md`):
  `scripts/uopgen/uopgen.rb --validate` checks each program uopgen emits against the scalar one by executing the C abstractly
  (tiling, vector tails, double-buffered copies as asynchronous DMA, VTCM staging, the arena), `scripts/uopgen/fuzz.rb` audits
  random graphs and option sets (optionally run against the scalar program), `lean/NfcxxIR/Poly.lean` proves the reordering
  criterion and checks the traces (`nfcxx_ir poly`), and QBE's vectorizer checks each vector loop it builds for dependences
  inside one vector (`3rd/qbe` `vec.c`, `tools/test-vecchk.sh`); `tests/uop/validate/run.sh`.
