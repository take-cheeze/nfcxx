- `tools/prof/nfcgrind.c`: callgrind-style instruction counts without valgrind. It single-steps a program under ptrace
  (every thread, across exec) and counts each retired instruction at its function (the ELF symbols, PLT entries as
  `NAME@plt`, C++ names demangled) and its source line (the DWARF line table of a `-g` build: `./nfcxx -g` on Path B, the
  gcc backend, gcc or clang). Calls and returns are followed on a shadow stack, so the output, in callgrind's format, has
  call counts and inclusive costs, and `callgrind_annotate` and KCachegrind read it. `--collect-from=main` skips the
  loader's start-up, `--annotate` prints the counted source lines. The program's own functions and lines agree exactly
  with callgrind's (`--skip-plt=no`) in `tests/nfcgrind/run.sh` (`docs/notes/nfcgrind.md`).
