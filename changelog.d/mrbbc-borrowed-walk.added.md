- mrbbc: `mrbbc_each_borrowed` (and `nfcx_each_borrowed` in mruby_compat) reports, after a collection, the live Strings
  that borrow their bytes and the C data objects, so a platform can tell whether memory under a borrow is still in use.
