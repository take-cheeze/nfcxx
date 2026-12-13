- nfcast-rb's interpreter dispatches a statement through a step function of one type instead of a virtual `exec`, so the
  chain of statements is a chain of tail calls that clang guarantees (`[[clang::musttail]]`) at every optimisation level,
  not only at `-O2`. GCC keeps `-foptimize-sibling-calls`. `tests/mrbbc/lower/*.rb` give the same output and status as
  before (docs/notes/nfcast-rb.md).
