- QBE's register allocator takes for a temporary the register it has at the other end of an edge to a block that is done, and no
  longer prefers a register that a call overwrites for one that is live across calls. `sqlite3.c` has 45% fewer register moves, is
  7% smaller and runs 6% fewer instructions; the other targets gain too, and QBE takes the same time.
