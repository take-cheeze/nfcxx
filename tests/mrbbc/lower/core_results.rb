# CORE_RESULTS (tests/mrbbc/runtime/mrbbc_core_results.inc): the edge cases of every line, on receivers of the classes
# themselves, of subclasses of theirs and of the program's classes. A build with --check-core-results and a runtime built
# -DMRBBC_CHECK_RESULTS asserts each result's kind (core_results.flags and the suite's MRBBC_LOWER_FLAGS / RT_CFLAGS).
class MyStr < String; end
class MyAry < Array; end
class MyHash < Hash; end
class Bag
  include Enumerable
  def initialize(a) = @a = a
  def each
    i = 0
    while i < @a.size
      yield @a[i]
      i += 1
    end
    self
  end
end

def ints(a, b)
  [a & b, a | b, a ^ b, a << 3, a >> 2, a % 7, -a, ~a, a.abs, a.floor, a.ceil, a.round, a.truncate, a.to_i, a.to_f,
   a.even?, a.odd?, a.nil?, a.frozen?]
end
def floats(f, b)
  [f % b, f % 2.5, -f, f.abs, f.floor, f.ceil, f.round, f.truncate, f.to_i, f.to_f]
end
def big
  x = 1 << 70
  m = -4611686018427387904
  [x & 255, x | 1, x ^ x, x >> 70, x % 7, -x, ~x, x.abs, (-x).abs, x.even?, x.odd?, -m, m.abs, (1 << 62) << 2, m % -1,
   7 % 2.5, -7 % 3, 7 % -3]
end
def sizes(a, s, h)
  [a.size, a.length, a.empty?, s.size, s.length, s.empty?, h.size, h.length, h.empty?]
end
def strs(s)
  [s.split, s.split(","), s.split(",", 2), s.gsub("a", "b"), s.tr("a", "z"), s.chars, s.bytes,
   s.start_with?("a"), s.end_with?("a"), s.include?("a"), s.empty?, s.nil?]
end
def hashes(h) = [h.keys, h.key?(:a), h.has_key?(:z), h.include?(:a), h.empty?]
def asks(x)
  [x.nil?, x.is_a?(Object), x.kind_of?(Array), x.instance_of?(String), x.respond_to?(:size), x.respond_to?(:zz, true),
   x.equal?(x), x.frozen?, !x, x != 1]
end

objs = [1, 1.5, 1 << 70, nil, true, false, :a, "", "a", [], [1], {}, (1..3), MyStr.new("a"), MyAry.new, MyHash.new,
        Bag.new([1]), Object.new, Object, 1.0 / 0]
out = [
  ints(5, 3), ints(-9, 1 << 70), ints(1 << 65, 3), floats(7.5, 2), floats(-7.5, -2.5), floats(1.0e30, 3), big,
  sizes([], "", {}), sizes([1, 2], "ab", { a: 1 }), sizes(MyAry.new, MyStr.new, MyHash.new),
  strs(""), strs("a,b a"), strs(MyStr.new("a,b a")), hashes({}), hashes({ a: 1 }), hashes(MyHash.new),
  Bag.new([1, 2]).include?(2), Bag.new([]).include?(2), (1..3).include?(2), ("a".."c").include?("b"), [nil].include?(nil),
  "A".ord, "3x".to_i, nil.to_i,
  "".to_f, nil.to_f, "".chars, "".bytes, "".split(","), [].size
]
objs.each { |x| out << asks(x) }
out
