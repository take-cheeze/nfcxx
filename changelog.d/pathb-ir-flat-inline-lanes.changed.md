- `pathb-ir-flat`'s inliner walks the functions by lanes before its first round (sizes, call sites, call cycles and what
  refuses a copy), and puts a rewritten caller together with one copy less. On `sqlite3.c` the inliner takes 117 ms where
  it took 165 and `nfcc -c` 1.86 s where it took 1.94 on 32 processors, the same object. `--lanes-min` under 256 also
  lets `FlatLanes` start a lane for that few items (the tests).
