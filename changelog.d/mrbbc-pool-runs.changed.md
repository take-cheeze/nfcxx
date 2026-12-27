- mrbbc: a program built with the conservative collector (Discourse and its C extensions) allocates from runs of free memory that one pass of
  the sweep makes, and a closure takes only the memory its nesting depth needs, where each took over 512 bytes.
