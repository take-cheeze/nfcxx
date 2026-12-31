- mrbbc: the runtime's call of an arithmetic, ordering or bit operator behind its inline way for small integers is a
  rarely run block (SLOW_RARE, `--no-slow-rare`): pathb-cg places it behind the function's other code and stores the
  operator's operands to the frame only there. About 2% of the CPU time of nfld's RISC-V link and of optcarrot.
