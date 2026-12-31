- `nfcxx` starts a C++ compile sooner and ends it sooner. The three questions it asks the host compiler (dialect, include
  directories, GNU version) run at once while the driver loads (`scripts/nfcxx-host-probe.rb`), not one after the other
  in the middle of its start. `uname` is read from `/proc` in three more places. The borrow check's native
  build is started by the compile itself, not through `scripts/mrb.rb`, whose own Ruby start was half of the check's time
  for a small unit. An empty C++ file compiles in 77 ms where it took 107, a unit of five standard headers in 439 ms where
  it took 467, and a link of one object in 58 ms where it took 79; the objects are the same.
