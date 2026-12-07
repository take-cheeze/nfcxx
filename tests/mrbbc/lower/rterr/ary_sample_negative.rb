# Array#sample of a negative count (mrbbc_ary_sample): CRuby's ArgumentError (the pinned mruby has no sample)
def pick(xs, n) = xs.sample(n)
pick([1, 2, 3], 1).size + pick([1, 2], -1).size
