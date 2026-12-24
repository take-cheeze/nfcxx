- mrbbc: with `--shared-dispatch`, a block iterator's loop and `Klass.new` are one runtime call per site, for smaller
  code; such a loop is slower than one compiled in place.
