- Path B borrow checker: layout records now describe direct bases (`<baseN>`) and unions (`(union-of ...)`), so
  std::string and its relatives get them. The gate loads `pathb-string.effects`. A contract can return memory an
  argument owns (`(owned K KIND)`, std::string's buffer) and take an argument's address only (`(addr T)`, as
  `std::addressof` does); summary inference finds both. On the first-party census, verified inferred summaries rise
  from 16,571 to 35,723.
