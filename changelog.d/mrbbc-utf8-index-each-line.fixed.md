- mrbbc: `String#[]` and `#slice` with Integer indices work on non-ASCII UTF-8 strings (they count characters), and
  `String#each_line` with a block works when a program class also defines `each_line`.
