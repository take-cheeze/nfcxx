- Path B: converting a null pointer to a base class two or more levels up gives a null pointer instead of a
  null-dereference trap. EDG lowers that conversion as `&(*(Mid *)p).__b_Base`, a member of `*p`, which the address-only
  rule for `&p->__b_N` did not cover; dn2cpp's generated code converts possibly null array pointers to its object
  base before every `ArgumentNullException` check (`tests/pathb-qbe/cases/base_null_two_levels.cpp`; a read through
  such a member still traps, `traps/base_member_null_read.cpp`).
