- `nfcxx -fno-rtti` and `-fno-exceptions` work on both back ends: `typeid` or `throw` is an error and the feature macros are undefined,
  as with GCC. Path B ignored the options and the gcc back end refused them. `-frtti` and `-fexceptions` undo them.
- Path B no longer ignores unknown `-f` and `--` options silently: one that would change the program (`-fshort-enums`, `-ftrapv`) is
  refused, another gets a warning, and a hint for GCC's optimizer stays silent.
- `nfcxx --trace=FILE` with a file that cannot be written, and a `.cu` build with no `ptxas`, end with a message and no longer with
  a Ruby backtrace.
