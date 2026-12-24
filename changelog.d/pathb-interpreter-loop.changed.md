- Path B compiles an interpreter's loop (computed `goto` or a large `switch`) to much faster code: Lua 5.4 runs 3 to 6 times
  faster on x86-64 (1.3 to 1.6 times gcc's time), and in 2.7 times fewer instructions on C-SKY. Volatile loads are inline.
