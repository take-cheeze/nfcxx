- mrbbc lowers a method's `&b` block parameter as a value (kept, tested, called later, also in core-class overrides such
  as `Array#sort(&block)`), wide `def self.m` bodies, and assignable `$stdout`/`$stderr` with IO output methods.
