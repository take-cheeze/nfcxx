- `pathb-ir-flat`'s compiled helper has worker threads on x86-64 Linux: a large unit's IR is read by up to 8 lanes, each with
  its own table of names (joined afterwards in the text's order, so the forms are the same), and its functions are measured by
  lanes before `--parts` lays them out. With the helper's 8-byte values, `nfcc -c sqlite3.c` takes 2.36 s where it took 2.87 on
  32 processors, the same object; the passes' peak memory is 317 MB where it was 162.
