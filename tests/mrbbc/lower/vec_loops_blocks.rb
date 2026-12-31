# VEC_LOOPS of a block: the first iterations of times, upto, each, each_with_index, each_index, map, sum and inject run as chunks
# in the creator's frame (map's items go into the iterator's Array, sum's into its accumulator; where the creator is a
# block, the locals of the frame it was made in are read and written there), and the iterator calls the block for the rest. The chunks run where the receiver is the iterator's own
# (an Array, an Integer, a Range of Integers) and what a `while` loop's chunks assume holds.

def add(a, b, c, n)
  n.times { |i| c[i] = a[i] + b[i] }
  c
end

def total(a)
  s = 0
  a.each { |x| s += x }
  s
end

def dot(a, b)
  s = 0
  a.each_with_index { |x, i| s += x * b[i] }
  s
end

def range_sum(a, from, to)
  s = 0
  (from...to).each { |i| s += a[i] }
  s
end

def range_incl(a, c, to)
  (0..to).each { |i| c[i] = a[i] ^ i }
  c
end

def fib_like(a, c, n)
  2.upto(n) { |i| c[i] = a[i - 1] + a[i - 2] }
  c
end

def halves(a, c)
  a.each_index { |i| c[i] = a[i] >> 1 }
  c
end

def in_place(a)
  a.each_with_index { |x, i| a[i] = x * 3 + 1 }
  a
end

def shift_up(a)   # stores what the next iteration reads: the block runs
  n = a.size - 1
  n.times { |i| a[i + 1] = a[i] + 1 }
  a
end

def carry(a, b, n)   # the same when a and b are one Array, which the chunks' guard tests
  n.times { |i| b[i + 1] = a[i] + 1 }
  b
end

def carry_items(a, b)   # the item is the receiver's, the store is through a local
  a.each_with_index { |x, i| b[i + 1] = x + 1 }
  b
end

def shift_down(a)   # a store below the item read: from 0 it is the last item's, and the block runs
  a.each_with_index { |x, i| a[i - 1] = x + 1 }
  a
end

def two_sums(a)
  s = 0
  t = 0
  a.each { |x| s += x; t ^= x }
  [s, t]
end

def last_seen(a, c)   # a local the block only writes: the last iteration is the block's
  last = nil
  a.each_with_index { |x, i| last = x; c[i] = x - 1 }
  [last, c[-1]]
end

def twice(a) = a.map { |x| x * 2 + 1 }
def squares(a) = a.sum { |x| x * x }
def plus_size(a, b) = a.map { |x| x + b.size }
def copy(a) = a.map { |x| x }
def range_map(a, b, from, to) = (from...to).map { |i| a[i] + b[i] }   # the items start at the Array's 0: chunks from 0 only
def range_squares(a, from, to) = (from..to).sum { |i| a[i] * a[i] }
def inject_from(a) = a.inject(0) { |t, x| t + x }
def inject_first(a) = a.inject { |t, x| t + x }
def inject_dot(a, b, n) = (0...n).inject(0) { |t, i| t + a[i] * b[i] }
def reduce_xor(a) = a.reduce(5) { |t, x| t ^ x }
def inject_last(a) = a.inject(0) { |_t, x| x }             # no sum: the iterator's
def inject_range(m, n) = (m..n).inject { |t, i| t + i }
def map_and_sum(a)
  s = 0
  r = a.map { |x| s += x; x >> 1 }
  [s, r]
end

def bytes_of(s, d)
  s.bytesize.times { |i| d.setbyte(i, s.getbyte(i) ^ 0x5a) }
  d
end

def byte_total(s)
  t = 0
  s.bytesize.times { |i| t += s.getbyte(i) }
  t
end

def in_block(n)   # the creator is a block
  out = []
  3.times do |k|
    a = Array.new(n) { |i| i * 7 % 100 + k }
    c = Array.new(n, 0)
    m = n
    m.times { |i| c[i] = a[i] * 2 - k }
    s = 0
    c.each { |x| s += x }
    out << s
  end
  out
end

def outer_locals(a, b, c, reps, n)   # the creator is a block, and the Arrays are locals of the frame it was made in
  reps.times { n.times { |i| c[i] = a[i] + b[i] + 1 } }
  c
end

def outer_sum(a, reps)   # a sum into a local two frames out
  s = 0
  reps.times { a.each { |x| s += x } }
  s
end

def outer_changes(a, c, others)   # the outer block gives the local another value between the loops
  out = []
  others.each do |o|
    a.each_with_index { |x, i| c[i] = x + 3 }
    out << c[0] << c[-1]
    c = o
  end
  out << c.class
end

def outer_kept(a, c, reps)   # the frame two out is a closure's too
  f = -> { c[1] }
  reps.times { a.each_with_index { |x, i| c[i] = x ^ 6 } }
  [f.call, c[-1]]
end

def three_deep(a, c, reps)   # a local three frames out: the iterator's
  s = 0
  reps.times { 2.times { a.each { |x| s += x } } }
  1.times { reps.times { |k| a.each_with_index { |x, i| c[i] = x + k } } }
  [s, c[0], c[-1]]
end

def kept(a, c)   # the creator's frame is a closure's too
  f = -> { a.size + c.size }
  a.each_with_index { |x, i| c[i] = x + 2 }
  [f.call, c[0], c[-1]]
end

def with_break(a)   # more than one run of instructions: the block
  s = 0
  a.each { |x| break if x > 600; s += x }
  s
end

def with_self(a, c)
  a.each_index { |i| c[i] = bump(a[i]) }
  c
end
def bump(x) = x + 1

def checksum(a) = a.inject(0) { |s, x| (s * 31 + (x.is_a?(Integer) ? x : 7)) % 1000000007 }
def show(tag, a) = puts("#{tag}: #{a.size} #{checksum(a)} #{a[0, 5].inspect} #{a[-4, 4].inspect}")
def try(tag)
  r = yield
  if r.is_a?(Array) && r.size > 8 then show(tag, r) else puts "#{tag}: #{r.inspect}" end
rescue => e
  puts "#{tag}: #{e.class}"   # (some of the messages differ from mruby's)
end

N = 1300
base = Array.new(N) { |i| (i * 37) % 1000 - 300 }
other = Array.new(N) { |i| (i * 91) % 777 - 500 }

try("add") { add(base, other, Array.new(N, 0), N) }
try("add short") { add(base, other, Array.new(4, 0), N) }          # the stores grow c
try("add past the end") { add(base, other, Array.new(N, 0), N + 3) }
try("add none") { add(base, other, Array.new(N, 0), 0) }
try("add negative") { add(base, other, Array.new(N, 0), -5) }
try("total") { total(base) }
try("dot") { dot(base, other) }
try("dot short") { dot(base, other[0, 700]) }                      # b[i] is nil
try("range sum") { range_sum(base, 0, N) }
try("range sum part") { range_sum(base, 100, 900) }
try("range sum from below 0") { range_sum(base, -3, N) }           # a[-3] counts from the end
try("range sum empty") { range_sum(base, 9, 2) }
try("range incl") { range_incl(base, Array.new(N, 0), N - 1) }
try("fib like") { fib_like(base, Array.new(N, 0), N - 1) }
try("halves") { halves(base, Array.new(N, 0)) }
try("in place") { in_place(base.dup) }
try("shift up") { shift_up(base.dup) }
try("carry two") { carry(base, Array.new(N + 1, 0), N) }
try("carry one") { one = base.dup; carry(one, one, N - 1) }
try("carry items") { carry_items(base, Array.new(N + 1, 0)) }
try("shift down") { shift_down(base.dup) }
try("two sums") { two_sums(base) }
try("last seen") { last_seen(base, Array.new(N, 0)) }
try("in block") { in_block(N) }
try("kept") { kept(base, Array.new(N, 0)) }
try("outer locals") { outer_locals(base, other, Array.new(N, 0), 3, N) }
try("outer locals, one Array") { z = Array.new(N, 1); outer_locals(z, z, z, 2, N) }
try("outer locals, frozen") { outer_locals(base, other, Array.new(N, 0).freeze, 2, N) }
try("outer locals, a String") { outer_locals(base, other, "x" * N, 1, 3) }
try("outer locals, short") { outer_locals(base, other, [], 2, N).size }
try("outer sum") { [outer_sum(base, 3), outer_sum(1..10, 2), outer_sum([], 2), outer_sum(base, 0)] }
try("outer changes") { outer_changes(base, Array.new(N, 0), [Array.new(N, 0), {}, Array.new(N, 0), nil]) }
try("outer kept") { outer_kept(base, Array.new(N, 0), 2) }
try("three deep") { three_deep(base, Array.new(N, 0), 2) }
try("with break") { with_break(base) }
try("with self") { with_self(base, Array.new(N, 0)) }
try("twice") { twice(base) }
try("squares") { squares(base) }
try("plus size") { plus_size(base, other) }
try("copy") { r = copy(base); [r == base, r.equal?(base), r.size] }
try("map and sum") { s, r = map_and_sum(base); [s, r.size, checksum(r)] }
try("range map") { range_map(base, other, 0, N) }
try("range map part") { range_map(base, other, 7, N - 7) }
try("range map none") { range_map(base, other, 5, 5) }
try("range map past the end") { range_map(base, other, 0, N + 2) }
try("range squares") { range_squares(base, 0, N - 1) }
try("range squares part") { range_squares(base, 300, 1100) }
try("inject") { [inject_from(base), inject_first(base), inject_dot(base, other, N), reduce_xor(base), inject_last(base)] }
try("inject of none") { [inject_from([]), inject_first([]), inject_first([7]), inject_from([7]), inject_dot(base, other, 0)] }
try("inject of a Range") { [inject_from(1..2000), inject_range(5, 2500), inject_range(5, 5), inject_range(6, 5)] }
try("inject from a Float") { base.inject(0.5) { |t, x| t + x } }
try("inject from a String") { %w[a b c].inject("") { |t, x| t + x } }
try("twice of none") { twice([]) }
try("twice of one") { twice([4]) }
try("squares of none") { squares([]) }
try("twice of a Range") { twice(1..2000) }
try("squares of a Range") { squares(1..2000) }
try("twice of a Hash") { twice({ 1 => 2 }) }
try("twice frozen") { r = twice(base.dup.freeze); [r.frozen?, r.size] }

# other receivers of the same calls
try("each of a Hash") { total({ 1 => 2 }) }                        # a pair
try("each of a Range") { total(1..1000) }
try("each of a Range of Floats") { total(1.0..3.0) }
try("each_with_index of a Hash") { dot({ 5 => 6 }, base) }
try("each_with_index of a Range") { dot(0...N, base) }
class Evens < Array
  def each
    i = 0
    while i < size
      yield self[i] if i.even?
      i += 1
    end
    self
  end
  def [](i) = i.is_a?(Integer) ? super(i) || 0 : super
end
try("each of a subclass") { total(Evens.new(base)) }
try("items of a subclass") { add(Evens.new(base), other, Array.new(N, 0), N + 2) }
try("times of a Float") { add(base, other, Array.new(N, 0), 12.5) }
try("frozen") { add(base, other, Array.new(N, 0).freeze, N) }
try("frozen in place") { in_place(base.dup.freeze) }
try("one Array") { one = base.dup; add(one, one, one, N) }

# what the chunks assume, broken: at the first, a middle and the last index, and at a chunk's edge
[0, 1, 511, 512, 513, 700, N - 2, N - 1].each do |at|
  [2**62, -(2**62), 2**61, 1.5, nil, :s, 2**70].each do |bad|
    a = base.dup
    a[at] = bad
    try("add #{at} #{bad.inspect}") { add(a, other, Array.new(N, 0), N) }
    try("total #{at} #{bad.inspect}") { total(a) }
    try("dot #{at} #{bad.inspect}") { dot(a, other) }
    try("dot other #{at} #{bad.inspect}") { dot(other, a) }
    try("range sum #{at} #{bad.inspect}") { range_sum(a, 0, N) }
    try("in place #{at} #{bad.inspect}") { in_place(a) }
    try("two sums #{at} #{bad.inspect}") { two_sums(a) } unless bad.is_a?(Float)   # (mruby takes Integer ^ Float)
    try("twice #{at} #{bad.inspect}") { r = twice(a); [r.size, r[at], r[at - 1], r[-1]] }
    try("squares #{at} #{bad.inspect}") { squares(a) }
    try("copy #{at} #{bad.inspect}") { r = copy(a); [r.size, r[at], r == a] }
    try("range map #{at} #{bad.inspect}") { r = range_map(a, other, 0, N); [r.size, r[at], r[-1]] }
    try("range squares #{at} #{bad.inspect}") { range_squares(a, 0, N - 1) }
    try("inject #{at} #{bad.inspect}") { inject_from(a) }
    try("outer locals #{at} #{bad.inspect}") { r = outer_locals(a, other, Array.new(N, 0), 2, N); [r[at], r[-1]] }
    try("outer sum #{at} #{bad.inspect}") { outer_sum(a, 2) }
    try("inject first #{at} #{bad.inspect}") { inject_first(a) }
    try("inject dot #{at} #{bad.inspect}") { inject_dot(a, other, N) }
  end
end
big = Array.new(N) { |i| 2**60 + i }
try("total big") { total(big) }
try("dot big") { dot(big, big) }
try("floats") { total(Array.new(N) { |i| i * 0.25 }) }
try("twice big") { twice(big) }
try("inject big") { [inject_from(big), inject_first(big)] }
try("squares big") { squares(big) }
try("twice floats") { twice(Array.new(N) { |i| i * 0.25 }) }
try("squares floats") { squares(Array.new(N) { |i| i * 0.25 }) }

bytes = (0...N).map { |i| (i * 7 + i / 3) % 256 }.pack("C*")
try("bytes of") { bytes_of(bytes, "\0" * N).bytes }
try("bytes of short") { bytes_of(bytes, "\0" * 9) }                # setbyte past the end raises
try("byte total") { byte_total(bytes) }
