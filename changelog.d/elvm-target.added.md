- ELVM target: `scripts/elvm-build.rb prog.cpp -o prog.eir` lowers a C or C++ program to ELVM's EIR (github.com/shinh/elvm),
  from which ELVM's `elc` reaches Brainfuck, Whitespace, Befunge, sed, TeX and its other back ends. The emitter
  (`scripts/pathb-eir-emit.rb`) keeps x86-64's layout and integer semantics exact: one memory cell per byte, every
  integer operation in an EIR helper routine; a C runtime (`lib/elvm/elvm_rt.c`: `printf`, `malloc`, `new`/`delete`, the
  string functions, `atexit`) is lowered by the same front end and linked in. Floating point is refused and a throw
  stops the program. `tools/eir-run` is an EIR interpreter for the tests. `tests/elvm/run.sh`, `docs/notes/elvm.md`.
