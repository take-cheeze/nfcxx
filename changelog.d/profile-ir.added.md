- `./nfcxx --profile-ir`: Path B writes a counter into each basic block of the program's assembly
  (`scripts/pathb-ircount.rb`) and takes each instruction's source line from the debug info (`.loc`), so the program writes
  callgrind-format Ir per function and per line at exit when `NFCXX_PROFILE_IR` names a file at start-up
  (`lib/prof/nfcxx_ir.c`; call counts, and gprof-style inclusive estimates). The counts agree with callgrind and nfcgrind
  (`tests/profile-ir/run.sh`). By default each function has a counted copy, entered when counting is on, so a build with the
  counting off runs at 1.0 to 1.14 times its native time; with it on, 1.0 to 2.7 times (`docs/notes/profile-ir.md`, "Cost").
  Counters are per thread by default (`--profile-ir=MODE,tls|global|atomic`; `--pic` code uses globals): no update is lost,
  and four threads in one loop run 5.4 times faster than with shared counters. A program and its instrumented shared objects
  write one file, objects closed with `dlclose` stay in it, and a forked child writes its own.
