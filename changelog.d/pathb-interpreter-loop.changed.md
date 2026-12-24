- Path B compiles an interpreter's loop (computed `goto` or a large `switch`) to much faster code: Lua 5.4 runs 3 to 6 times
  faster on x86-64 (1.3 to 1.6 times gcc's time), and in 2.7 times fewer instructions on C-SKY. Volatile loads are inline.
- Path B makes smaller code on x86-64 Linux: Lua 5.4 is 27% smaller (now the size of gcc's) and about 13% faster, SQLite
  25% smaller. An access through a null pointer there ends with SIGSEGV instead of SIGABRT where the access itself faults;
  `-fno-delete-null-pointer-checks` keeps the check and its abort. C functions not marked `inline` are inlined up to 1.2
  times the module's size (`NFCXX_INLINE_PLAIN_GROWTH`).
