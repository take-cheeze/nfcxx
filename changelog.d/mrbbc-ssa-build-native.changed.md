- Path B: the SSA route (`scripts/pathb-ssa-build`, the default emitter) now runs as a native mrbbc helper when it is built
  (`scripts/setup-mrbbc-scripts.rb`) and fresh, and the unit's IR is at most `NFCXX_SSA_BUILD_MRBBC_MAX` bytes (default 1 MiB).
  Larger units, and a helper that fails, fall back to CRuby. `NFCXX_PATHB_SSA_BUILD_BACKEND=ruby|mrbbc` forces one or the
  other. The default cutoff for the native `pathb-ir-opt` helper (`NFCXX_IR_OPT_MRBBC_MAX`) is raised from 512 KiB to 2.5 MiB.
  Both helpers give byte-identical output to CRuby on every captured input. CPU time of `NFCXX_BACKEND=pathb tests/run.sh`
  went from 37.9 s to 34.2 s. Above the cutoffs the helpers are still slower than CRuby and need 3 to 8 times its memory
  (`docs/notes/mrbbc-pathb-speed.md`, "pathb-ssa-build and the size cutoffs").
- mrbbc: `unpack("m")` and `unpack("m0")` (base64), `zero?`/`positive?`/`negative?`/`nonzero?` of a Bignum, and
  `String#lines` in a program that defines a method `lines` of its own. Sends to a class or module receiver and
  `case ... when SomeClass` are faster.
