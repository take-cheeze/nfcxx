- OCaml front end (`tools/ocamlbc`, `./nfcxx prog.ml -o prog`): the bytecode executable of ocamlc 4.14, the standard
  library included, is lowered to Path B IR (one region per function) and built through QBE, on OCaml's own runtime
  (libcamlrun) with a dispatcher in place of its interpreter. GC, exceptions, callbacks from C, `Marshal` of closures
  and `-g` backtraces behave as under ocamlrun; 18 programs match ocamlrun's output and exit status
  (`tests/ocamlbc/run.sh`, `.github/workflows/ocamlbc.yml`, `docs/notes/ocaml-pathb.md`).
