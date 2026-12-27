- mrbbc: `File.write` and `File.binwrite` with an offset. `IO#readpartial` reads no more of a pipe than it was asked for, so that another
  process can read on.
