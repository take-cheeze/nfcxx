# BLK_REC_DYN: a literal block given to a compact send is a record of the caller's frame, which the runtime's send keeps
# for a method that only yields and moves to the heap for any other callee. One site calls, in turn, receivers whose method
# of the name yields, keeps the block (&b stored), passes it on, yields from a block of its own, is method_missing, or is
# redefined between rounds; the kept blocks are called after their makers' frames were handed back and reused.
class BrYield
  def go(x)
    yield(x) + yield(x + 1)
  end
end
class BrKeep
  attr_reader :held
  def initialize = @held = []
  def go(x, &b)
    @held << b
    b.call(x)
  end
end
class BrPass
  def go(x, &b)
    [x, x + 1].map(&b).sum
  end
end
class BrInner
  def go(x)
    [x].each { |v| return yield(v) * 2 }
    0
  end
end
class BrMissing
  attr_reader :held
  def initialize = @held = []
  def method_missing(name, *args, &b)
    @held << b
    b.call(args[0]) + 1000
  end
  def respond_to_missing?(*) = true
end
class BrLater
  def go(x)
    yield(x)
  end
end
def br_site(o, n)
  a = n * 10
  s = "n#{n}"
  o.go(n) { |v| v + a + s.size }
end
def br_break(o, n)
  a = n
  r = o.go(n) { |v| break v + a + 500 if v > 2; v }
  r + 1
end
def br_return(o, n)
  o.go(n) { |v| return -v if v.odd?; v }
end
def br_raise(o, n)
  o.go(n) { |v| raise ArgumentError, "e#{v}" if v % 4 == 0; v }
rescue ArgumentError => e
  e.message
end
def br_nested(o, n, keep)
  a = n + 3
  o.go(n) { |v| keep << -> { a + v }; v }
end
objs = [BrYield.new, BrKeep.new, BrPass.new, BrInner.new, BrMissing.new, BrLater.new]
out = []
keep = []
3.times do |round|
  6.times do |n|
    objs.each do |o|
      out << br_site(o, n) << br_break(o, n) << br_return(o, n) << br_raise(o, n) << br_nested(o, n, keep)
    end
  end
  if round == 0
    class BrLater
      def go(x, &b)
        (@held ||= []) << b
        b.call(x) + 7
      end
      attr_reader :held
    end
  elsif round == 1
    class BrYield
      def go(x)
        yield(x) * 3
      end
    end
  end
end
# the runtime's iterators at such a site: a plain Array, a Hash and an Integer run the record; a lazy Enumerator keeps the
# block for later, as do chunk and slice_when where they are lazy, and an Enumerator and a Struct take the heap's closure
def br_each(o, n)
  t = 0
  o.each { |*v| t += v.flatten.sum + n }
  t
end
def br_map(o, n)
  a = n
  o.map { |v| v.is_a?(Array) ? v.sum + a : v + a }
end
def br_select(o, n)
  a = n
  o.select { |v| v > a }
end
def br_times(o, n)
  t = 0
  o.times { |i| t += i + n }
  t
end
def br_fetch(o, n)
  a = n
  o.fetch(99) { |k| k + a }
end
def br_slice(o, n)
  a = n
  o.slice_when { |x, y| y > x + a }
end
# (methods of the program with these names make the sites compact sends, which hand the record to whatever answers)
class BrColl
  def initialize(a) = @a = a
  def each
    i = 0
    while i < @a.size
      yield @a[i]
      i += 1
    end
    self
  end
  def map
    r = []
    i = 0
    while i < @a.size
      r << yield(@a[i])
      i += 1
    end
    r
  end
  def select = map { |v| v }.select { |v| yield(v) }
  def times = yield(@a.size)
  def fetch(k) = yield(k * 2)
  def slice_when = [[yield(1, 2)]]
end
BrPair = Struct.new(:a, :b)
its = [[1, 2, 3], { 1 => 2, 3 => 4 }, 1..4, BrPair.new(5, 6), [4, 5].each, [7, 8, 9].lazy, BrColl.new([3, 1, 2])]
lazies = []
4.times do |n|
  its.each do |o|
    out << br_each(o, n)
    m = br_map(o, n)
    m.is_a?(Array) ? out << m : lazies << m
    s = br_select(o, n)
    (s.is_a?(Array) || s.is_a?(Hash)) ? out << s : lazies << s
  end
  out << br_times(n + 2, n) << br_fetch({ 1 => 2 }, n) << br_fetch([1], n)
  c = BrColl.new([n, 1])
  out << br_times(c, n) << br_fetch(c, n) << br_slice(c, n)
  lazies << br_slice([1, 2, 4, 9, 10, 11], n)
end
out << lazies.map(&:to_a)
held = objs[1].held + objs[4].held + objs[5].held
[out.size, out.map(&:to_s).join(",").size, out.first(40), out.last(20), held.size, held.first(30).each_with_index.map { |b, i| (b.call(i) rescue "x").to_s }.join(","),
 keep.size, keep.first(40).map(&:call)].inspect
