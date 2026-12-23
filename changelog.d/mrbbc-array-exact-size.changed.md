- mrbbc: the first buffer of an Array of a known size (a slice, a `dup`, a literal) is that size, not the next power of two. An Array
  that grows still doubles.
