# CORE_REDEF_LOWER: a collection's each that the program defines is what Enumerable's names run on (mrbbc_each_wrap), also a
# loop that the lowering would inline, and a splat; a method the class has of its own in CRuby (Array#map) keeps its own.
class Array
  def each
    yield 100
    self
  end
end
class Range
  def each
    yield 10
    yield 20
    self
  end
end
class Hash
  def each
    yield :z, 9
    self
  end
end
def g(r) = r.map { |x| x + 1 }
a = [1, 2, 3]
h = { a: 1, b: 2 }
s = []
a.each_with_index { |x, i| s << [x, i] }
looped = []
for x in (1..3); looped << x; end
res = [g(0..3), (0..3).map { |x| x + 1 }, (0..3).select { |x| x > 0 }, (0..3).to_a, [*(1..3)], looped, (0..3).inject(0) { |t, x| t + x },
 s, a.map { |x| x }, a.sum, a.inject(0) { |t, x| t + x }, a.find { true }, a.include?(100), a.flat_map { |x| [x] },
 h.map { |k, v| [k, v] }, h.count, h.find { true }, (1..3).send(:map) { |x| x }, (1..3).send(:to_a)]
res
