- nfcast-rb: on-stack replacement. A call running in the interpreter when the compiled object arrives moves to compiled
  code at its next loop back-edge, so a long `while` loop in the top-level program switches in the run that compiles it
  (a 20-million-iteration top-level loop: 4.6 s on every run before, 0.15 s now on its first run; the loop's back-edges
  now count toward starting the compile). The tier compiles an extra entry per function with a loop, which continues the
  call on the interpreter's own slot memory (the precise GC's frames stay registered where they are) from its registers.
  `NFCAST_RB_OSR_AFTER=N` switches at a chosen back-edge for tests; `NFCAST_RB_STATS=1` counts the back-edges and the
  replacements.
