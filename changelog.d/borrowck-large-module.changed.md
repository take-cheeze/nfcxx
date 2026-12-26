- The borrow checker takes less time on many modules (`tools/pathb-cg/x64-isel.cpp` 6.5 to 4.6 s) with the same answers: it reads the IR
  without a list of tokens, and no longer copies the table of call effects for each candidate summary. `tools/mrbbc/mrb_lower.cpp`
  (216 MB of IR), which ran out of 9 GB of memory, now takes 6 GB and about 4.5 minutes.
  It uses no more processes than the free memory holds, and a checker that is killed for lack of memory no longer fails the build.
