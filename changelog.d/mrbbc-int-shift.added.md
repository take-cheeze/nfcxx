- mrbbc lowers `Integer#<<` and `Integer#>>` of Integer and Bignum receivers with mruby 4.0's semantics (a negative count
  shifts the other way, Bignum results, floored right shifts, mruby's TypeError and RangeError cases), and documents that
  `LOADL` of an integer constant past 64 bits builds a runtime Bignum.
