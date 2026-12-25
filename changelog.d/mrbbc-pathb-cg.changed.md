- mrbbc: native builds (the driver's compiled helpers, `scripts/mrbbc-run.rb`, bc2cpp's worlds, native gems and CRuby extensions)
  take their code from Path B's own generator, `tools/pathb-cg`, through the new `scripts/mrbbc-codegen`. `NFCXX_PATHB_CODEGEN=qbe`
  is QBE, which also serves the hosts that pathb-cg does not have.
