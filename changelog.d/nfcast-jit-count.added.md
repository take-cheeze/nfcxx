- nfcast JIT: exact counts of the compiled loops' instructions. `NFCAST_JIT_COUNT=FILE` puts a counter before each straight run of a
  loop's machine code and writes the instructions retired per Lua line in callgrind's format at exit (`NFCAST_JIT_COUNT_INSTR=1`: per
  instruction), with the loops' calls of the interpreter's helpers. In a program built with `nfcxx --profile-ir`, `NFCXX_PROFILE_IR`
  puts the loops in that runtime's file next to the interpreter's own functions. Every instruction's count agrees with callgrind's
  (`tests/ast/jitcount_check.py`); the counted code runs at 1.0 to 2.0 times the JIT's time (docs/notes/ast.md, "JIT counts").
