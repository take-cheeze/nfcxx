- nfcast-rb (`lib/ast/rb`, `docs/notes/nfcast-rb.md`): Ruby run at once by an interpreter of mrbbc's lowered Path B IR,
  against the same runtime as the compiled programs, then switched at call boundaries to the same IR compiled through
  QBE in a detached background process and cached on disk (`NFCAST_RB_TIER=background|sync|off`). The interpreter
  passes the whole lowering suite (`MRBBC_BACKEND=nfcast-rb tests/mrbbc/lower/run.sh`). `tests/nfcast-rb/run.sh`
  checks that each program gives the same output interpreted, compiled, cached and switched midway.
