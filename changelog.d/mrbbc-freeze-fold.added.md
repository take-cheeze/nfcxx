- mrbbc: `nil?` of a receiver the type facts prove is not nil, `frozen?` of a bool, and `is_a?`, `kind_of?` and `instance_of?` of a proven
  instance against a proven program class are answered at compile time, with no dispatch. The class facts now go only to classes whose
  whole superclass chain the program states (or a core class); a class with an external superclass keeps its sends.
  `tests/mrbbc/lower/freeze_fold.rb`, `tests/mrbbc/lower/facts/gate_external.rb`.
