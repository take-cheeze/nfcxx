- csky: 4-byte structs that are only copied or accessed as a word are promoted like scalars, aligned struct copies are
  words instead of bytes, and returning one no longer needs a frame pointer.
