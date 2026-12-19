- mrbbc: a method's function returns the unwind flag as it leaves (`mrbbc_gc_leave_u`), and a direct call of it tests
  that result instead of calling `mrbbc_unwinding` after it.
