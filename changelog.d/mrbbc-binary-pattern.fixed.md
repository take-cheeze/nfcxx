- mrbbc: a binary String with high bytes works as a pattern (`"\xff".b` for `gsub`) instead of raising RegexpError, and a number on the
  left of `==` asks an object with an `==` of its own.
