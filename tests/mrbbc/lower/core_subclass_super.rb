# super from a method of a subclass of Array or Hash, of its own subclass, or of a module it includes or prepends, runs the core
# class's builtin of the name on self
class Row < Array
  def [](i) = i.is_a?(Symbol) ? "sym" : super
  def []=(i, v)
    super(i, v * 10)
  end
  def <<(v)
    super(v + 1)
  end
  def push(*v)
    super(*v.map { |x| x - 1 })
  end
  def size = super + 100
  def first(*a) = [:first, super]
  def map
    r = super { |x| yield(x) + 1 }
    r << :end
  end
  def each(&b)
    super(&b)
    :each
  end
  def +(o) = [:plus, super]
  def ==(o) = [super]
  def join(s = "-") = [super(s)]
  def include?(x) = !super
  def select(&b) = super.reverse
  def pop = [super]
  def index(x) = [super(x)]
  def to_a = super.dup
  def inspect = [super].first + "Row"
  def delete_at(i) = [super]
  def concat(o) = super(o.map { |x| x * 2 })
  def reverse = [super]
  def slice(a, b) = [super]
end

class SubRow < Row
  def [](i) = [super]
  def size = super + 1000
end

module Loud
  def fetch(k, d = nil) = [:fetch, super]
  def []=(k, v)
    super(k.to_s, v)
  end
  def key?(k) = super(k.to_s)
  def each
    super { |k, v| yield k + "!", v }
  end
  def delete(k) = [super(k.to_s)]
  def merge(o) = [super.to_a]
  def keys = super.map { |k| k + "?" }
end

class Tab < Hash
  include Loud
end

module Front
  def [](k) = [:front, super]
  def size = super * 2
  def last = super + 0.5
end

class Pre < Array
  prepend Front
  def size = super + 1
end

class PreTab < Hash
  prepend Front
end

def try
  yield
rescue NoMethodError => e
  e.class
end

module Nowhere
  def no_such_thing = super
end

class Lost < Array
  include Nowhere
  def nor_this(a) = super
end

$out = []
def note(*v) = $out << v

r = Row.new
r << 1 << 2
r.push(5, 6)
r[1] = 7
note r[0], r[1], r[:a], r.size, r.first, r.first(2), r.length
note r.map { |x| x * 2 }
seen = []
note r.each { |x| seen << x }, seen
note r + [1], r == [1], r.join, r.join("+"), r.include?(4), r.include?(40)
note r.select { |x| x > 4 }, r.index(4), r.to_a, r.inspect, r.reverse, r.slice(1, 2)
note r.pop, r.delete_at(0), r.concat([1, 2]).class, r.to_a

s = SubRow.new
s << 3 << 4
note s[0], s[:x], s.size, s[-1]

t = Tab.new
t[:a] = 1
t[:b] = 2
got = []
t.each { |k, v| got << [k, v] }
note got, t.keys, t.key?(:a), t.key?(:z), t.fetch("a"), t.fetch("q", 9), t.delete(:a), t.merge({"c" => 3}), t.length

p1 = Pre.new
p1 << 1 << 2
note p1[0], p1.size, p1.last
p2 = PreTab.new
p2[:k] = 3
note p2[:k], p2.size

# leaving the builtin early leaves the program's methods in place
class Row
  def find_big
    each { |x| return x if x > 2 }
    nil
  end
  def each_stop = each { |x| break [x, size] }
  def safe(i)
    [fetch(i), size]
  rescue IndexError
    [:none, size]
  end
  def fetch(i) = super
end
note r.find_big, r.each_stop, r.safe(0), r.safe(50), r.size, r[:z]
nested = []
r.each { |x| r.each { |y| nested << x + y if x != y } }
note nested
note try { Lost.new.no_such_thing }, try { Lost.new.nor_this(1) }

$out.map(&:inspect).join("\n")
