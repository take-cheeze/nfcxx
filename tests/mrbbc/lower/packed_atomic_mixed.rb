# PACKED_ATOMIC with what could break it: one call site of shared, atomic_get, atomic_set, fetch_add and compare_and_set whose
# receivers are packed instances, program objects with methods of those names, one with method_missing and values with none;
# a packed class's own ones and super in them; computed names; and a member read in place around the calls.
P = Struct.packed(n: :u32, w: :i64)
class Counter
  attr_reader :n
  def initialize(n) = @n = n
  def atomic_get(k) = [:get, k, @n]
  def atomic_set(k, v) = (@n = v; [:set, k])
  def fetch_add(k, by)
    @n += by
    [:added, k]
  end
  def compare_and_set(k, a, b) = [:cas, k, a, b]
  def self.shared(n) = [:own_shared, n]
end
class Loud < P
  def self.shared(n) = [:loud, super(n + 1)]
  def fetch_add(m, by) = super(m, by * 2) + 1000
  def atomic_get(m) = [super]
  def atomic_set(m, v) = super(m, v + 1)
  def compare_and_set(*a) = [super, n]
end
class Ghost
  def n = 0
  def method_missing(m, *a) = [m, *a]
  def respond_to_missing?(*) = true
end
def go(x)
  a = x.n
  r = [x.fetch_add(:n, 3)]
  b = x.n
  r << x.atomic_set(:n, 50) << x.n << x.compare_and_set(:n, 50, 60) << x.n << x.atomic_get(:n)
  [a, b, x.n, r]
end
out = []
all = [P.new(1), Counter.new(1), P.shared(2)[1], Loud.new(1), Ghost.new, P.array(1)[0], Loud.shared(1)[1][0]]
2.times { all.each { |x| out << go(x) } }
out << [P, Counter, Loud].map { |c| s = c.shared(2); [s.class, s[1].class] }
[1, nil, "s", [1], P, Struct.new(:n).new(1), P.shared(1)].each do |x|
  out << [(x.fetch_add(:n, 1) rescue $!.class), (x.atomic_get(:n) rescue $!.class), (x.atomic_set(:n, 1) rescue $!.class),
          (x.compare_and_set(:n, 1, 1) rescue $!.class), (x.shared(1).class rescue $!.class)]
end
r = P.shared(1)[0]
names = %w[fetch_add atomic_get atomic_set compare_and_set]
out << [r.public_send(names[0], :w, -4), r.public_send(names[1], :w), r.public_send(names[2], :w, 9), r.public_send(names[3], :w, 9, 10)]
out << [r.w, P.send([:shared][0], 3).size, Loud.new(5).public_send([:fetch_add][0], :n, 1)]
def r.fetch_add(m, n) = [:single, super]
out << [r.fetch_add(:w, 1), r.w, P.new.fetch_add(:w, 1)]
out
