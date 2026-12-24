- The Rust borrow check (`scripts/mrustc-borrowck.rb`) checks closures given to the standard library instead of refusing them: iterator
  adaptors (`map`, `filter`, `enumerate`, `zip`, `chain`, ...), `for_each`, `fold`, `find`, `collect`, `extend`, `sort_by`, `retain` and the
  closure methods of `Option` and `Result`. What a closure captures stays borrowed while the adaptor is used, and what it
  stores keeps its loans. `str::split`, `lines` and `split_whitespace` give pieces that borrow the str.
