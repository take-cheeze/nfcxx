- Path B IR: the variable of an `if` or `switch` init-statement no longer gets its `scope-end` at the end of the
  compiler-generated block that initializes it, so the borrow checker stops reporting `use-after-scope` for its use in
  the condition and the branches (seen in libstdc++'s `std::pair` `operator<=>`). It ends with the `if` or `switch`.
