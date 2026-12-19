- mrbbc keeps `uniq { }` (and `uniq!`) and `Hash#key(v)` as the builtins' fallback when the program defines a method of
  the name: an Array's or a Hash's call no longer raises NoMethodError.
