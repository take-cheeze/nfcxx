# Builtin iterators run as loops in their caller (iter_inline): each, map, collect, times, upto and downto with a literal
# block call the block's function directly, without a closure. A receiver of another kind takes the builtin's call.
def sum_each(a)
  s = 0
  a.each { |x| s += x }
  s
end

def map_sq(a)
  a.map { |x| x * x }
end

def find_first(a, k)
  a.each { |x| return x if x > k }
  nil
end

def brk(a)
  a.each { |x| break x * 10 if x > 2 }
end

def brk_map(a)
  a.map { |x| break :stopped if x == 3; x }
end

def nxt(a)
  a.collect { |x| next 0 if x.odd?; x }
end

def times_sum(n)
  t = 0
  r = n.times { |i| t += i }
  [t, r]
end

def upto_list(a, b)
  r = []
  v = a.upto(b) { |i| r << i }
  [r, v]
end

def downto_list(a, b)
  r = []
  v = a.downto(b) { |i| r << i }
  [r, v]
end

def mutate(a)
  out = []
  a.each { |x| out << x; a.pop if x == 1 }
  [out, a]
end

def grow(a)
  n = 0
  a.each { |x| n += 1; a << x + 10 if a.size < 6 }
  [n, a]
end

def given_in_block
  r = []
  [1, 2].each { |x| r << block_given? }
  r
end

def yield_in_block
  [1, 2].map { |x| yield x }
end

def rescue_cross(a)
  begin
    a.each { |x| raise ArgumentError, "bad #{x}" if x == 2 }
  rescue ArgumentError => e
    e.message
  end
end

def ensure_cross(a, log)
  a.each do |x|
    begin
      return x if x == 2
    ensure
      log << x
    end
  end
  nil
end

def fallback_hash(h)
  s = []
  h.each { |k, v| s << k << v }
  s
end

def fallback_range(r)
  t = 0
  r.each { |x| t += x }
  [t, r.map { |x| x + 1 }]
end

def pair_each(a)
  r = []
  a.each { |x, y| r << y << x }
  r
end

def no_params(n)
  c = 0
  n.times { c += 1 }
  [1, 2].each { c += 10 }
  c
end

def self_in_block
  [1].map { |x| self.class }
end

def kept_proc(a)
  k = 1
  pr = ->(x) { x + k }
  s = 0
  a.each { |x| s += pr.call(x) }
  [s, a.map { |x| pr.call(x) }, pr.call(10)]
end

def strings(n)
  a = (1..n).to_a
  a.map { |x| "s#{x}" * 2 }.map { |s| s.upcase }
end

def same(a)
  a.each { |x| x }.equal?(a)
end

def multi(a)
  a.each_with_index.map { |x, i| x * i }
end

def gen
  [1, 2, 3].each { |x| Fiber.yield x * 2 }
  :done
end

def nested(a)
  t = 0
  a.each { |x| t += x }
  a.each { |x| [x, x].each { |y| t += y } }
  t
end

def opt_params(a)
  a.map { |x, y = 5| [x, y] }
end

top = 0
[1, 2, 3].each { |x| top += x }
3.times { |j| top += j * 100 }
f = Fiber.new { gen }
fr = [f.resume, f.resume, f.resume, f.resume]
res = [sum_each([1, 2, 3]), map_sq([1, 2, 3]), find_first([1, 5, 7], 4), find_first([1], 4), brk([1, 2, 3, 4]), brk([1]),
 brk_map([1, 2, 3, 4]), nxt([1, 2, 3, 4]), times_sum(4), times_sum(0), times_sum(-2), upto_list(2, 5), upto_list(5, 2),
 downto_list(5, 2), mutate([3, 1, 2, 4]), grow([1, 2]), given_in_block, yield_in_block { |v| v * 7 },
 rescue_cross([1, 2, 3]), ensure_cross([1, 2, 3], log = []), log, fallback_hash({a: 1, b: 2}), fallback_range(1..4),
 pair_each([[1, 2], [3, 4]]), no_params(3), self_in_block, kept_proc([1, 2]), strings(3), same([1]), multi([5, 6, 7]),
 fr, nested([1, 2]), opt_params([1, [2, 3]]), top]
res
