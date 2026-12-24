- `lib/backtrace/nfcxx_backtrace.h`: fast call stack capture for C and C++ by following frame pointers, which Path B's code
  always keeps (about 44 ns for 24 frames against 1.9 us for the unwinder), and an exact one through `_Unwind_Backtrace`
  (`docs/notes/fast-backtrace.md`, `tests/backtrace/run.sh`).
