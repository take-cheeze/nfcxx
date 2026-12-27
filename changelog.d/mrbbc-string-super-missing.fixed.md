- mrbbc: a `super` in a method of a String subclass raises NoMethodError when the program has removed String's method of that name, and
  the error of a `super` with nothing above it has its `name` and `receiver`.
