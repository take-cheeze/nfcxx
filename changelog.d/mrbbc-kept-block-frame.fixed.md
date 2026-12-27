- mrbbc: a block given to a program's own `each` (or another iterator's name) that keeps it (`def each(&b) = @b = b`) read its
  locals from a frame that was gone when the block ran later. A module prepended to Array, String or Hash now comes before
  the class's builtin methods, and its `super` runs them.
