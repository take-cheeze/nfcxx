- The borrow checker takes less time on many modules (`tools/pathb-cg/x64-isel.cpp` 6.5 to 4.6 s) with the same answers: it reads the IR
  without a list of tokens, and no longer copies the table of call effects for each candidate summary. `tools/mrbbc/mrb_lower.cpp` is
  still too large for the compiled checker in 9 GB of memory.
