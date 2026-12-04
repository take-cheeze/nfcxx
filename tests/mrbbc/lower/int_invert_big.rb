# Integer#~ on a Bignum (-x - 1) and on a Fixnum; the .want is CRuby's value (mruby 4.0 gives ~(0xffff << 60) as -...159)
a = ~(0xffff << 60)
b = ~(-(1 << 70))
c = ~5
[a, b, c, ~a == (0xffff << 60)]
