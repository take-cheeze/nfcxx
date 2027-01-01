- mrbbc: the lowering says that a function's frame of registers is its own between calls (`(own "frame")`) and where a
  register dies (`(dead R 8 NIL)`, from the liveness of the live roots; `--no-frame-dead` says neither), and
  `tools/pathb-cg` then makes a store to a register only where something may read it (`Opt::delay`, the IL's `own` and
  `dead`): on a rarely run way's call instead of the way that is taken, or not at all. The C emitter and nfcast-rb ignore
  both statements. optcarrot: 44.13M to 43.48M instructions a frame.
