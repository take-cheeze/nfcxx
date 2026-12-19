- mrbbc: a direct-bound send whose callee is a small register-only body (straight-line code, at most 24
  instructions, mandatory parameters only, no constant, block, rescue or send) is lowered into the caller's frame with
  the callee's registers mapped, as bc2cpp's CALL_INLINE did; `--no-inline-calls` turns it off. Sites that need the
  callee's prologue (Float-return or argument-facts specialization, the escape plan) keep their call. The 180-frame
  optcarrot checksum is unchanged.
