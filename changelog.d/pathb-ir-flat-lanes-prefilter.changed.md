- `pathb-ir-flat`'s compiled helper does two more steps by lanes: the unused definitions of a unit are found by pieces of its
  text at once, and each part of a large unit gets its names and its text from a lane instead of a forked process. With the
  runtime changes for worker threads, `nfcc -c sqlite3.c` takes 2.22 s where it took 2.38 on 32 processors, and the passes
  on a C++ unit of five standard headers 49 ms where they took 65, the same objects; the passes' peak memory on `sqlite3.c`
  is 402 MB where it was 357. `NFCXX_IR_FLAT_TIMES=1` prints the time of each step.
