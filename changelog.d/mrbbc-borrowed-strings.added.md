- mrbbc runtime: `mrbbc_str_new_static` makes a String that borrows its bytes (ROM, a mapped file) instead of copying them;
  its first mutation copies them. mruby_compat's `mrb_str_new_static` and `mrb_str_modify` use it, so a native's NOFREE
  String (the Wio's QSPI-mapped game database) costs no heap. A `z` argument is NUL-terminated in place when the String's
  buffer has room, instead of a copy that was never freed. A long `byteslice` of a borrowed String borrows the same bytes.
