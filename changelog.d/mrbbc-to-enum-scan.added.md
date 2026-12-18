- mrbbc lowers `recv.to_enum(:m, args).map { }` and `.each { }` for a String's `scan` (the block runs per match with `$~`
  set) and for a program method that yields, and `MatchData#dup`. `Regexp.last_match.dup` inside such a block keeps its match.
