- nfcast-rb runs the IR the lowering makes now: the inline Float code of the word layouts (`double` values, `i2f`, `fadd`,
  `fsub`, `fmul`, `fdiv`, `lt.f`, `le.f`, and the double argument of `mrbbc_flt_box`), the inline integer division (`cdiv`,
  `crem`), and labels inside an `if`'s branches. `MRBBC_BACKEND=nfcast-rb tests/mrbbc/lower/run.sh` passes again (51
  programs failed to load).
