- Path B borrow checker: `switch` statements are checked (each case and the default are successors of the value;
  `break` leaves the switch, and a case without one falls through). An owned pointer (a string's buffer) may be
  passed to an `external` argument such as `operator delete`, when its owner's loan is active (exclusive for a
  `void` pointee). Summary inference no longer offers `external` for a struct pointee, which had ended the search.
