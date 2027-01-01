- mrbbc: a Bignum compared with a Float is exact, as CRuby's. `<=>` answers -1, 0 or 1 (nil for NaN) where it returned
  false, and `sort` of Bignums mixed with Floats no longer raises ArgumentError.
