# The blockless Array#sum of Floats (0, then + each in order, as mruby's Enumerable#sum), and of an Array whose Float items
# the lowered code keeps unboxed (map's result, a literal stored into): its items stay unboxed.
xs = [1.5, 2.25, 3]
ys = xs.map { |x| x * 0.5 }
s1 = ys.sum
y0 = ys[0]
w = [0.0, 0.0, 0.0]
i = 0
while i < 3
  w[i] += i * 1.25
  i += 1
end
r = [xs.sum, [1, 2, 3].sum, [1, 2.5].sum, [2.5, 1].sum, [].sum, s1, ys.sum, ys, y0.equal?(ys[0]), w.sum, w]
r << [1e308, 1e308].sum << [Float::NAN].sum.nan? << [-0.0].sum << [1, 2**40, 0.5].sum
r << (begin; [1.0, "a"].sum; rescue NotImplementedError, TypeError => e; e.class; end).class
r
