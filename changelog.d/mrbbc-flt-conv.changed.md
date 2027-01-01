- mrbbc: `to_i` and `truncate` of an arithmetic operator's Float result take the Float unboxed (FLT_CONV,
  `mrbbc_flt_send0`): no box and no lookup for a value an Integer word holds, in a program that defines no method of
  the name. DOOM Ruby's frame takes 102M instructions instead of 114M.
