- mrbbc closed world: a core iterator called without a block (`each_slice(2)`, `group_by`, `find`, `cycle`, ... of an Array, Hash, Range,
  Set, Struct or Enumerable object) gives CRuby's Enumerator, with its name, arguments and size, where its value is kept.
  `Enumerator#+`, `chain` of any Enumerable, and Enumerators over a Range without an end work.
- mrbbc closed world: `Enumerator::Lazy` has all of CRuby's stages (`chunk_while`, `slice_when`, `zip`, `flat_map`, `eager`, `Lazy.new`, ...),
  shows them in `inspect`, takes no more of its source than the result needs, and can be reopened by the program.
