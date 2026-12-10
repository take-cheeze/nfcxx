- mrbbc: `File.open` no longer loses its File to the garbage collector the first time it defines the File's read methods,
  which raised `FrozenError` under GC stress.
