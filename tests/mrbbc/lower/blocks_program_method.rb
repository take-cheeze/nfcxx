# Literal blocks given to program methods that only yield them or call them through &b (pblk_sites): the closure is a
# record of the caller's frame and the method's second entry calls the block directly. Exits out of the block, errors,
# ensure, fibers, the collector, and callees that keep the block (before and after a redefinition).
class Bag
  def initialize(*a)
    @a = a
  end

  def each
    i = 0
    while i < @a.size
      yield @a[i]
      i += 1
    end
    self
  end

  def each_call(&blk)
    i = 0
    while i < @a.size
      blk.call(@a[i], i)
      i += 1
    end
    self
  end

  def maybe(&b)
    return :none unless b
    b.call(:x)
  end

  def two
    [yield(1), yield(2, 3)]
  end

  def given
    block_given?
  end

  def in_rescue
    begin
      yield 5
    rescue ArgumentError => e
      "rescued #{e.message}"
    end
  end

  def guarded
    yield 1
  ensure
    $log << :ensured
  end
end

def my_times(n)
  i = 0
  while i < n
    yield i
    i += 1
  end
  n
end

$log = []
out = []
bag = Bag.new(1, 2, 3, 4)

# plain yields, and the caller's locals written by the block
def sum_of(b)
  s = 0
  b.each { |x| s += x }
  s
end
out << sum_of(bag)
t = 0
my_times(5) { |i| t += i * i }
out << t

# b.call with two arguments, a nil test of &b, block_given?, two yields of different arity
pairs = []
bag.each_call { |x, i| pairs << [x, i] }
out << pairs
out << bag.maybe { |v| [v, :called] }
out << bag.maybe
out << bag.given { }
out << bag.given
out << bag.two { |a, b| [a, b] }

# break: the call's value; next: the yield's value; return from the block: through the program method
out << bag.each { |x| break x * 10 if x == 3 }
out << my_times(4) { |i| next if i.odd?; $log << i }
def find_first(b, k)
  b.each { |x| return x if x > k }
  :none
end
out << find_first(bag, 2)
out << find_first(bag, 9)
def nested_return
  my_times(3) do |i|
    my_times(3) { |j| return [i, j] if i + j == 3 }
  end
  :never
end
out << nested_return

# an error raised in the block, through the method, rescued by the caller (a method with a rescue yields: its yield is
# in a protected region); ensure in the method; a rescue in the method
def catching
  yield
rescue => e
  "caught #{e.message}"
end
def each_raising(b)
  b.each { |x| raise "boom #{x}" if x == 2 }
end
out << catching { each_raising(bag) }
out << catching { bag.guarded { raise "inner" } }
out << bag.guarded { |x| x + 1 }
out << bag.in_rescue { |v| raise ArgumentError, "bad #{v}" }
out << bag.in_rescue { |v| v * 3 }

# the collector: Strings made in the block and kept by the caller
def strings(n)
  acc = []
  my_times(n) { |i| acc << ("s" * (i % 3 + 1)) + i.to_s }
  acc.size.to_s + ":" + acc.last
end
out << strings(300)

# fibers: the block yields to a fiber's resumer in the middle of the method's loop
def fiber_body
  r = 0
  my_times(3) { |i| r += Fiber.yield(i) }
  r
end
f = Fiber.new { fiber_body }
fv = [f.resume]
fv << f.resume(10)
fv << f.resume(20)
fv << f.resume(30)
out << fv

# a recursive yielder, and a site in a block of another site
def walk(n, &b)
  return if n == 0
  b.call(n)
  walk(n - 1, &b)
end
w = []
walk(3) { |n| w << n }
out << w
grid = []
my_times(2) { |i| bag.each { |x| grid << i * 10 + x if x < 3 } }
out << grid

# another method of the same name that keeps the block: the lookup picks it, and the block outlives the call
class Keeper
  def each(&b)
    @b = b
    self
  end

  def run(v)
    @b.call(v)
  end
end
def keep(o)
  base = 100
  o.each { |x| base + x }
end
k = keep(Keeper.new)
out << k.run(5)
out << sum_of(bag)

# a redefinition at run time to a method that keeps the block, then back to one that yields
def runner
  yield 1
end
def use_runner(tag)
  local = tag
  runner { |v| "#{local}-#{v}" }
end
out << use_runner(:a)
def runner(&b)
  $kept = b
  :kept
end
out << use_runner(:b)
out << $kept.call(7)
junk = []; 2000.times { |i| junk << "x" * (i % 50) }
out << $kept.call(8)
def runner
  yield 2
end
out << use_runner(:c)

# a method redefined (define_method) from inside the block it is running
class Flip
  def flip
    yield
  end

  def self.redefine
    define_method(:flip) do |&b|
      $flipped = b
      :stored
    end
  end
end
def flipper(o)
  r = []
  seen = 0
  3.times do
    r << o.flip do
      seen += 1
      Flip.redefine
      [:yielded, seen]
    end
  end
  r << seen
end
out << flipper(Flip.new)
out << $flipped.call

# __send__ takes the block on the heap path
sent = []
out << bag.__send__(:each) { |x| sent << x }.class
out << sent

# a method that passes its block on to a builtin iterator: the record goes on for a plain Array or an Integer, and moves
# to the heap for a Hash, an object whose each keeps it, and another forwarder
class Fwd
  def initialize(a)
    @a = a
  end

  def each(&b) = @a.each(&b)
  def map_it(&b) = @a.map(&b)
  def count_to(n, &b) = n.times(&b)
  def from(n, &b) = n.upto(n + 2, &b)
  def inner = @a
end
def fwd_sum(o)
  s = 0
  o.each { |x| s += x }
  s
end
out << fwd_sum(Fwd.new([1, 2, 3]))
out << fwd_sum(Fwd.new(1..4))
out << fwd_sum(Fwd.new(Fwd.new([5, 6])))
out << fwd_sum(Fwd.new(bag))
hs = []
Fwd.new({a: 1, b: 2}).each { |k, v| hs << [k, v] }
out << hs
kf = Fwd.new(Keeper.new)
kf.each { |x| x * 2 }
out << kf.inner.run(21)
out << Fwd.new([1, 2, 3]).map_it { |x| x * x }
c = 0
out << Fwd.new([]).count_to(4) { |i| c += i }
out << c
up = []
Fwd.new([]).from(3) { |i| up << i }
out << up
out << Fwd.new([7, 8, 9]).each { |x| break x if x > 7 }
def fwd_return(o)
  o.each { |x| return x * 100 if x == 2 }
  :none
end
out << fwd_return(Fwd.new([1, 2, 3]))
$log << :end
out << $log
out
