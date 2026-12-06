- mrbbc's blockless `each_with_index` (and `to_enum` of a method yielding
  several values) now hands its element and index to `map`, `flat_map`,
  `each`, `filter_map`, `find_index`, `count`, `all?`, `any?`, `none?`,
  `take_while` and `uniq` blocks as two values, as CRuby does:
  `%w[x y].each_with_index.map { |x| x }` is `["x", "y"]`, not the pairs.
