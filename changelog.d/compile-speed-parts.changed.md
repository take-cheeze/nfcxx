- Compiled helpers: a call of a method with one of `Enumerable`'s names (`map`, `find`, `first`) on an object of a program
  that has no `Enumerable` walked the constants of `Object` each time; the miss is now kept. The code generator
  (`pathb-ssa-build`) takes half the time on a part of `sqlite3.c` (1.12 s to 0.54 s), `lvm.c` compiles in 0.37 s where
  it took 0.45.
- A large unit's parts are written by several processes (`pathb-ir-flat --jobs`). With the line above, `nfcc -c sqlite3.c`
  takes 2.8 s where it took 3.5 (32 processors), and the object is the same.
- A compile no longer runs `uname` (six times for a C file) where `/proc` has the answer, and asks the host compiler for
  its include directories once, not twice: an empty C file compiles in 46 ms where it took 59, an empty C++ file in 68 ms
  where it took 85, and Lua's 33 files with 32 jobs in 470 ms where they took 577.
