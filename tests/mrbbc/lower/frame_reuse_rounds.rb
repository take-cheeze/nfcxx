# FRAME_REUSE (mrbbc_frame_done): a function with a block literal has its frame on the heap, and hands it back at its exit
# when no closure took it. Each method here is called many times in turn with calls that keep the frame (a Proc stored,
# a lambda returned, a block kept by the callee, a closure made in a block of the block) and calls that do not, and the
# kept closures must still read their own frames' locals after later calls reused whatever was handed back.
class FrKeep
  def initialize
    @kept = []
  end
  attr_reader :kept
  def hold(&b)
    @kept << b
    nil
  end
  def run
    yield 1
  end
  def twice
    yield(1) + yield(2)
  end
end
def fr_plain(k, n)
  a = n * 2
  b = a + 1
  k.run { |x| x + a + b }
end
def fr_untaken(k, n, take)
  a = n + 100
  return a unless take
  k.run { |x| x + a }
end
def fr_kept(k, n)
  a = n * 3
  b = "s#{n}"
  k.hold { [a, b, n] }
  a
end
def fr_lambda(n)
  a = n + 7
  c = 0
  -> { c += 1; a + c }
end
def fr_nested(k, n)
  a = n * 5
  k.run { |x| b = x + a; k.hold { a + b }; b }
end
def fr_raise(k, n)
  a = n
  k.run { |x| raise ArgumentError, "r#{a}" if a % 3 == 0; x + a }
rescue ArgumentError => e
  e.message.size + a
end
def fr_recur(k, n)
  a = n
  return 0 if n == 0
  k.twice { |x| x * a } + fr_recur(k, n - 1)
end
def fr_break(k, n)
  a = n + 1
  [1, 2, 3].each { |x| return x * a if x == 2 }
  0
end
k = FrKeep.new
lams = []
sum = 0
40.times do |i|
  sum += fr_plain(k, i)
  sum += fr_untaken(k, i, i.odd?)
  sum += fr_kept(k, i) if i % 4 == 0
  lams << fr_lambda(i) if i % 5 == 0
  sum += fr_nested(k, i) if i % 7 == 0
  sum += fr_raise(k, i)
  sum += fr_recur(k, i % 6)
  sum += fr_break(k, i)
end
[sum, k.kept.map(&:call), lams.map(&:call), lams.map(&:call), k.kept.size].inspect
