# Builtin iterators as loops (iter_inline) at depth 2 and more, and the builtins past each, map, times, upto and downto:
# each_with_index, select/filter, reject, inject/reduce, sum, count, any?, all?, each_with_object, step, Hash#each,
# each_pair, each_key, each_value and Range#each. Their values, break, next, return, raise, yield and the fallback
# receivers, compared with mruby.
def grid(a, b)
  s = 0
  a.each { |x| b.each { |y| s += x * y } }
  s
end

def tri(n)
  c = 0
  n.times { |i| n.times { |j| c += 1 if j < i } }
  c
end

# depth 3: the innermost block writes the method's local (level 2) and reads the middle block's (level 1)
def deep(n)
  out = []
  total = 0
  n.times do |i|
    mid = i * 100
    n.times do |j|
      inner = j * 10
      n.times { |k| total += 1; out << mid + inner + k if (i + j + k).even? }
    end
  end
  [out, total]
end

# depth 4, with upvars of every level
def deeper
  r = []
  [1, 2].each do |a|
    [3].each do |b|
      [5].each do |c|
        [7, 8].each { |d| r << a * b * c * d; a += 0 }
      end
    end
  end
  r
end

def brk(a)
  r = a.each { |x| a.each { |y| break y * 100 if y > x } }
  [r, a.each { |x| break x if x > 1 }]
end

def brk_inner(a)
  r = []
  a.each { |x| r << a.each { |y| break [x, y] if y >= x } }
  r
end

def ret_in(a)
  a.each { |x| a.each { |y| return [x, y] if x + y == 5 } }
  :none
end

def ret_deep(n)
  n.times { |i| n.times { |j| n.times { |k| return [i, j, k] if i + j + k == 4 } } }
  :none
end

def nxt(a)
  r = []
  a.each { |x| a.each { |y| next if y == x; r << [x, y] } }
  r
end

def raise_in(a)
  hits = []
  begin
    a.each { |x| a.each { |y| raise ArgumentError, "at #{x}/#{y}" if x == 2 && y == 3; hits << y } }
  rescue ArgumentError => e
    hits << e.message
  end
  hits
end

def ensure_in(a)
  log = []
  a.each do |x|
    begin
      a.each { |y| log << x * 10 + y; break if y == 2 }
    ensure
      log << :e
    end
  end
  log
end

def yields(a)
  r = []
  a.each { |x| a.each { |y| r << yield(x, y) if block_given? } }
  r
end

class Acc
  def initialize(k)
    @k = k
    @seen = []
  end

  def run(a)
    a.each { |x| a.each { |y| @seen << x * @k + y } }
    @seen
  end
end

def stats(a)
  r = []
  r << a.select { |x| x.even? }
  r << a.filter { |x| x > 2 }
  r << a.reject { |x| x.even? }
  r << a.inject(0) { |m, x| m + x }
  r << a.inject { |m, x| m * x }
  r << a.reduce(10) { |m, x| m - x }
  r << a.reduce { |m, x| m > x ? m : x }
  r << [].inject { |m, x| m + x }
  r << [].inject(7) { |m, x| m + x }
  r << [5].inject { |m, x| m + x }
  r << a.sum { |x| x * 10 }
  r << [].sum { |x| x }
  r << a.count { |x| x > 2 }
  r << a.any? { |x| x > 3 }
  r << a.any? { |x| x > 30 }
  r << a.all? { |x| x > 0 }
  r << a.all? { |x| x > 1 }
  r << [].all? { |x| false }
  t = []
  r << a.each_with_index { |x, i| t << x * i }
  r << t
  r << a.each_with_object([]) { |x, acc| acc << x if x.odd? }
  u = []
  r << 1.step(10, 3) { |k| u << k }
  r << 10.step(1, -4) { |k| u << k }
  r << 3.step(5) { |k| u << k }
  r << 5.step(3) { |k| u << k }
  r << u
  v = []
  r << (1..4).each { |k| v << k }
  r << (1...4).each { |k| v << k }
  r << (4..1).each { |k| v << k }
  r << v
  r
end

def hashes(h)
  r = []
  s = []
  r << h.each { |k, v| s << k << v }
  r << h.each_pair { |k, v| s << k + v }
  r << h.each { |pr| s << pr }
  r << h.each_pair { |k| s << k }
  r << h.each { |k, (a, b)| s << [k, a, b] }
  r << h.each_key { |k| s << k }
  r << h.each_value { |v| s << v }
  r << s
  r
end

def mutate(a)
  r = []
  b = a.dup
  r << b.select { |x| b << x + 10 if b.size < 6; x.odd? }
  r << b
  c = [1, 2, 3, 4, 5]
  r << c.each_with_index.to_a
  w = []
  c.each_with_index { |x, i| c.pop if i == 1; w << [x, i] }
  r << w
  d = [1, 2, 3]
  r << d.inject { |m, x| d << 4 if d.size < 4; m + x }
  h = { 1 => 2, 3 => 4 }
  seen = []
  h.each { |k, v| h[k + 10] = v; seen << k }
  r << seen << h
  g = { 1 => 2 }
  keys = []
  g.each_key { |k| g[k + 1] = 0 if g.size < 3; keys << k }
  r << keys
  r
end

def brk2(a)
  r = []
  r << a.inject { |m, x| break 99 if x == 3; m + x }
  r << a.select { |x| break :s if x == 2; true }
  r << a.count { |x| next false if x == 1; true }
  r << a.each_with_index { |x, i| break [x, i] if i == 1 }
  r << a.each_with_object([]) { |x, o| break o if x > 2; o << x }
  r << a.any? { |x| break :b if x == 2; false }
  r << a.sum { |x| break -1 if x == 4; x }
  r << 1.step(10, 2) { |k| break k if k > 4 }
  r << { 1 => 2 }.each { |k, v| break v }
  r << { 1 => 2 }.each_value { |v| break v * 5 }
  r << (1..5).each { |k| break k * 3 if k == 2 }
  r
end

def mixed(h, a)
  r = []
  h.each { |k, v| a.each_with_index { |x, i| r << [k, v, x, i] if i == k } }
  a.each { |x| r << a.map { |y| x * y }.sum }
  a.each { |x| r << a.select { |y| y > x }.size }
  r
end

# receivers that are not the builtin's take the call as before
def other_recv
  r = []
  r << [1, 2].each_slice(1).to_a.each { |x| }
  r << { a: 1 }.select { |k, v| v > 0 }
  r << { a: 1 }.reject { |k, v| v > 0 }
  r << { a: 1, b: 2 }.inject(0) { |m, (k, v)| m + v }
  r << { a: 1, b: 2 }.each_with_object([]) { |(k, v), o| o << k }
  r << { a: 1 }.each_with_index { |(k, v), i| }
  r << (1..3).select { |x| x.odd? }
  r << (1..3).inject { |m, x| m + x }
  r << [[1, 2], [3, 4]].each { |a, b| r << a + b }
  r << [[1, 2], [3, 4]].each_with_index { |(a, b), i| r << a + b + i }
  r << [1, 2, 3].each_with_index.map { |x, i| x * i }
  r
end

# a block made in a lambda or a define_method body runs through the yield path
class Dm
  define_method(:dm) { |a| s = 0; a.each { |x| a.each { |y| s += x * y } }; s }
end

def in_lambda(a)
  l = ->(b) { t = 0; b.each { |x| b.each { |y| t += x - y } }; t }
  [l.call(a), Dm.new.dm(a)]
end

def in_fiber(a)
  f = Fiber.new do
    a.each { |x| a.each { |y| Fiber.yield(x * 10 + y) } }
    :done
  end
  r = []
  5.times { r << f.resume }
  r
end

# the blocks allocate (run with MRBBC_GC_THRESHOLD=1 too)
def strings(n)
  r = []
  n.times { |i| n.times { |j| r << "#{i}-#{j}" * 2 } }
  { 'a' => 1, 'b' => 2 }.each { |k, v| r << k * v }
  r.select { |s| s.size > 6 }.each_with_object([]) { |s, o| o << s.upcase }
end

res = [grid([1, 2, 3], [4, 5]), tri(5), deep(3), deeper, brk([1, 2, 3]), brk_inner([1, 2, 3]), ret_in([1, 2, 3, 4]),
       ret_deep(3), nxt([1, 2]), raise_in([1, 2, 3]), ensure_in([1, 2, 3]), yields([1, 2]) { |x, y| x * y },
       Acc.new(10).run([1, 2]), stats([1, 2, 3, 4]), hashes({ 1 => 2, 3 => 4 }), mutate([1, 2, 3]), brk2([1, 2, 3, 4]),
       mixed({ 0 => :a, 2 => :b }, [5, 6, 7]), other_recv, in_lambda([1, 2, 3]), in_fiber([1, 2, 3]), strings(3)]
res
