# hash and eql? decide Array#uniq, |, &, -, union, difference, intersection, intersect?, Hash keys and Set members, as
# CRuby's: 1 and 1.0 are different, and a program's eql? and hash are honored (both must agree)
class Pt
  attr_reader :x, :y
  def initialize(x, y)
    @x = x
    @y = y
  end
  def eql?(o)
    o.is_a?(Pt) && x == o.x && y == o.y
  end
  def hash
    [x, y].hash
  end
  def inspect
    "P(#{x},#{y})"
  end
end
# eql? without a matching hash: the identity hashes differ, so no two are the same key
class OnlyEql
  def initialize(v)
    @v = v
  end
  attr_reader :v
  def eql?(o)
    true
  end
  def inspect
    "E#{v}"
  end
end
Pair = Struct.new(:a, :b)
r = []
r << [1, 1.0, 1, 2.0, 2].uniq << [[1], [1.0], [1]].uniq << ["a", "a", :a].uniq << [nil, false, nil].uniq
r << [Pt.new(1, 2), Pt.new(1, 2), Pt.new(2, 1)].uniq << [OnlyEql.new(1), OnlyEql.new(2)].uniq.size
r << [Pair.new(1, 2), Pair.new(1, 2), Pair.new(1.0, 2)].uniq.size
a = [1, 1.0, 1]
r << a.uniq! << a
r << ([1, 1.0] | [1, 1.0, 2]) << ([1, 2, 1.0] & [1.0]) << ([1, 2, 1.0] - [1]) << [1, 2].union([2.0], [3])
r << [1, 2, 3].difference([1], [3.0]) << [1, 2, 1.0].intersection([1.0, 1], [1]) << [1].union << [1, 2].intersect?([2.0])
r << ([Pt.new(1, 1), Pt.new(2, 2)] - [Pt.new(1, 1)]) << ([Pt.new(1, 1)] & [Pt.new(1, 1)]) << ([Pt.new(3, 3)] | [Pt.new(3, 3)])
h = { Pt.new(1, 2) => :p, 1 => :int, [1] => :ary }
r << h[Pt.new(1, 2)] << h[Pt.new(2, 1)] << h[1.0] << h[[1.0]] << h[[1]] << h.key?(Pt.new(1, 2))
h[Pt.new(1, 2)] = :q
r << h.size << h[Pt.new(1, 2)]
s = Set[Pt.new(0, 0), Pt.new(0, 0), OnlyEql.new(1), OnlyEql.new(1)]
r << s.size << s.include?(Pt.new(0, 0)) << s.include?(OnlyEql.new(1))
r << 1.eql?(1) << 1.eql?(1.0) << "a".eql?("a") << [1].eql?([1]) << [1].eql?([1.0]) << :a.eql?(:a) << Pt.new(1, 1).eql?(Pt.new(1, 1))
r << (1.hash == 1.hash) << ([1, "a"].hash == [1, "a"].hash) << (:s.hash == :s.hash) << ({ a: 1 }.hash == { a: 1 }.hash)
r << (Pt.new(5, 6).hash == Pt.new(5, 6).hash) << (nil.hash == nil.hash) << 1.hash.is_a?(Integer)
r
