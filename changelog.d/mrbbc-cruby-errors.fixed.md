- mrbbc: builtin errors have CRuby's classes and messages (conversions, frozen classes and modules, fibers, indices, shifts,
  comparisons). An empty `**h` passes no argument, `Object#<=>` is 0 or nil, `max_by` and `min_by` compare any keys with
  `<=>`, a shift by a huge count follows CRuby, `File.write` and `IO#write` take any value (`to_s`), and `unpack` of a
  short string no longer crashes.
