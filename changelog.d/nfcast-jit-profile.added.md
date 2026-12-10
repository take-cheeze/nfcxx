- nfcast (`lib/ast`): a sampling profiler of the loop JIT's machine code, per instruction (`nfcast_jitprof.hpp`; x86-64 Linux,
  opt-in, no dependency). `NFCAST_JIT_PROFILE=1` (or `=<hz>`) samples the CPU time of the thread running the compiled loops
  with SIGPROF and writes a report at exit (or `NFCAST_JIT_PROFILE_OUT=file`; the test driver takes `--jit-profile`): each
  loop by name ("for loop at test:3 in main chunk"), its samples by Lua line, and its instructions with their bytes, line and
  samples (`NFCAST_JIT_PROFILE_DISASM=1` adds objdump's decoding). The encoder now records each loop's instruction starts and
  a pc-to-line table (`jit::Code`); freed loops keep their samples for the report (docs/notes/ast.md, "JIT profile").
