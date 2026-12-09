- OCaml front end (`tools/ocamlbc`, `./nfcxx prog.ml -o prog`): the bytecode executable of ocamlc 4.14, the standard
  library included, is lowered to Path B IR (one region per function) and built through QBE, on OCaml's own runtime
  (libcamlrun) with a dispatcher in place of its interpreter. GC, exceptions, callbacks from C, `Marshal` of closures
  and `-g` backtraces behave as under ocamlrun; 19 programs match ocamlrun's output and exit status
  (`tests/ocamlbc/run.sh`, the `ocamlbc` job of `.github/workflows/ci.yml`, `docs/notes/ocaml-pathb.md`). Stack slots
  are kept in registers inside a basic block and floats stay unboxed there: n-body runs in 0.020 s (ocamlrun 0.40 s,
  ocamlopt 0.012 s).
