- CI (mrbbc): the job's matrix is `.github/ci-mrbbc-matrix.yml`, selected by `scripts/ci-scope.rb` like the `test` matrix.
  The full Cortex-M4 suites (four legs of 13-20 min) run on main and manual runs only; a pull request runs a smoke leg of
  43 fixtures in their place (fibers, GC, integer errors; about 4 min). The MMTk, 32-bit Arm and smoke legs start on a pull
  request only when the lowerer, the runtime, the fixtures, mrbc_rb, the C emitter, Naraku or the MMTk binding changed (the
  `mrbbc_cross` filter). The value 8 leg (35-59 min against a 60 min limit) is three legs and the value 4/16 leg two, so the
  slowest takes about 20 min. The required check, `build-and-test`, now also requires each selected mrbbc leg by name.
