- mrbbc: a builtin-named call (`size`, `first`, `sort`, `map { }`) on an instance of a program class with `method_missing`
  reaches `method_missing`, as in CRuby, so a proxy that forwards to an Array works. `send(name, *args, &block)` runs more
  builtins when the block is nil (and `map`, `each`, `select` and a dozen more with one), and `respond_to?` of an Array, a
  Hash or a String answers from CRuby's method names.
