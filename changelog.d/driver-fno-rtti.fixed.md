- `nfcxx -fno-rtti` works on both back ends: `typeid` is an error and `__GXX_RTTI` and `__cpp_rtti` are undefined, as with GCC.
  Path B ignored the option and the gcc back end refused it. `-frtti` turns it off again.
- `nfcxx --trace=FILE` with a file that cannot be written, and a `.cu` build with no `ptxas`, end with a message and no longer with
  a Ruby backtrace.
