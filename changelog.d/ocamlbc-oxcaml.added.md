- OCaml front end: OxCaml (5.4.0+ox) bytecode is taken too (`OCAMLC=.../oxcaml/bin/ocamlc ./nfcxx prog.ml`). It runs on
  OxCaml's runtime through `tools/ocamlbc/runtime/ocamlrt_ox.c`, with effect handlers (perform, continue, discontinue,
  fiber stacks), mixed blocks and backtraces. With OxCaml, the 19 programs of `tests/ocamlbc/run.sh` and two
  OxCaml-only ones (`progs-ox/`) match ocamlrun.
- OCaml front end: calls to known functions are jumps. These are self and mutual recursion (`OFFSETCLOSURE`) and
  closures found in an environment by a walk of the closure-making code. A small known callee in another function is
  copied into the caller, and a return into the same region jumps to its return point. Instructions executed: `fib`
  3.24G to 1.37G, binary-trees 5.88G to 2.44G, spectral-norm 1.15G to 0.56G (`docs/notes/ocaml-pathb.md`).
