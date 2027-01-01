# A Bignum against a Float: comparisons are exact and <=> answers -1, 0, 1 or nil, as CRuby (mruby differs: .want is CRuby's).
big = 2**70
vals = [2.0, 2.0**70, 2.0**80, -2.0**80, Float::INFINITY, -Float::INFINITY, Float::NAN]
[big, -big, big + 1].each do |a|
  vals.each do |f|
    r = [a <=> f, a == f, a != f, f <=> a, f == a]
    [:<, :<=, :>, :>=].each do |op|
      r << a.send(op, f) << f.send(op, a)
    end
    p r
  end
end
p (2**70 <=> 2.0), 2**70 < 2.5, 2.5 > 2**70
p (2**70 <=> 2**70 * 1.0), [2**70].max <=> 1.5, (2**70 + 0.5).class, [3.0, 2**70, -(2**70), 1].sort
p [1.0, 2**70].max, [2**64, 1.8446744073709552e19].uniq.size, 2**64 == 1.8446744073709552e19, 2**64 + 1 == 1.8446744073709552e19
