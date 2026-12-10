# The Array loops of Hash and Range receivers (it_src_begin): map, select, filter, reject, sum, inject and reduce with and
# without a value, each_with_index, each_with_object, any? and all? of a Hash's pairs (those it had at the start), and of a
# Range of Integers with count too; blocks of one parameter, of two (|k, v| takes the key and the value), of a pattern and
# of a rest; break, next and a return from the block; a raise across the loop; mutation in the block; the frames of the
# methods (map, select and reject keep them on the stack); and Strings made in the blocks.
def hash_ops(h)
  r = []
  r << h.map { |k, v| k + v } << h.map { |x| x } << h.map { |*x| x } << h.map { |k, v, w| [k, v, w] }
  r << h.select { |k, v| v.even? } << h.filter { |k, v| k > 1 } << h.reject { |k, v| k > 1 } << h.select { |x| x[0] == 3 }
  r << h.sum { |k, v| k * v } << h.sum { |x| x[1] } << h.sum { |k, v| v * 0.5 } << h.sum { |k, v| 2**62 }
  r << h.inject(0) { |a, (k, v)| a + v } << h.inject { |a, b| [a, b] } << h.reduce("x") { |a, kv| a + kv[0].to_s }
  idx = []
  r << h.each_with_index { |(k, v), i| idx << [k, v, i] }.size << idx
  r << h.each_with_index.map { |kv, i| [kv, i] }
  r << h.each_with_object([]) { |(k, v), acc| acc << k * v } << h.each_with_object({}) { |kv, acc| acc[kv[1]] = kv[0] }
  r << h.any? { |k, v| v > 4 } << h.any? { |k, v| v > 40 } << h.all? { |k, v| v > 1 } << h.all? { |x| x[0] < 3 }
  r
end

def hash_exits(h)
  r = []
  r << h.map { |k, v| break k * 100 if v > 3; v }
  r << h.select { |k, v| next false if k == 1; true }
  r << h.sum { |k, v| break :stop if k == 3; k }
  r << h.inject(0) { |a, (k, v)| break a if k == 5; a + k }
  r << h.any? { |k, v| break "early" }
  r << h.each_with_object([]) { |(k, v), acc| break acc if k == 3; acc << k }
  r
end

def hash_return(h)
  h.map { |k, v| return [:returned, k] if v == 4; k }
  :not_returned
end

def hash_mutate
  r = []
  h = { 1 => 2, 3 => 4 }
  r << h.select { |k, v| h[k + 10] = v if h.size < 4; true } << h.size
  h = { 1 => 2, 3 => 4 }
  r << h.reject { |k, v| h.delete(3); false } << h
  h = { 1 => 2, 3 => 4 }
  r << h.map { |k, v| h.clear; [k, v] } << h
  h = { 1 => 2, 3 => 4 }
  r << h.sum { |k, v| h[k + 1] = 0; v } << h.size
  h = { 1 => 2, 3 => 4 }
  r << h.each_with_index { |(k, v), i| h[k] = v * 10 } << h
  r
end

def range_ops(n)
  r = []
  r << (1..n).map { |i| i * i } << (1...n).collect { |i| -i } << (n..1).map { |i| i } << (-2..2).map { |*x| x }
  r << (1..n).select { |i| i.odd? } << (0...n).filter { |i| i > 2 } << (1..n).reject { |i| i.even? }
  r << (1..n).sum { |i| i * 2 } << (1...1).sum { |i| i } << (1..3).sum { |i| i * 1.5 } << (1..3).sum { |i| 2**62 }
  r << (0...n).inject(0) { |acc, i| acc + i } << (1..n).inject { |acc, i| acc * i } << (5...5).inject { |a, i| a + i }
  r << (1..n).reduce(100) { |a, i| a - i } << (1..3).inject { |*x| x }
  r << (1..n).count { |i| i > 2 } << (1..n).count { |i| false }
  pairs = []
  r << (3..n).each_with_index { |x, i| pairs << x * 10 + i } << pairs
  r << (1..n).each_with_object([]) { |i, acc| acc.unshift(i) }
  r << (1..n).any? { |i| i > 4 } << (1..n).any? { |i| i > 40 } << (1..n).all? { |i| i > 0 } << (1..0).all? { |i| false }
  r
end

def range_exits(n)
  r = []
  r << (1..n).map { |i| break i * 100 if i == 3; i }
  r << (1..n).select { |i| next true if i == 1; false }
  r << (1..n).inject { |a, i| break [a, i] if i == 4; a + i }
  r << (1..n).sum { |i| break -1 if i > 2; i }
  r
end

def range_return(n)
  (1..n).each_with_index { |x, i| return [x, i] if x == 3 }
  nil
end

def raises(h)
  log = []
  begin
    h.map { |k, v| log << k; raise ArgumentError, "bad #{k}" if v > 3; v }
  rescue ArgumentError => e
    log << e.message
  end
  begin
    (1..5).inject(0) { |a, i| log << i; raise "range #{i}" if i == 2; a }
  rescue => e
    log << e.message
  end
  log
end

def nested(h)
  h.map { |k, v| (1..v).sum { |i| i * k } } + (1..3).map { |i| h.select { |k, v| k > i }.size }
end

def strings(h)
  h.map { |k, v| "#{k}:" + v.to_s * 2 } + (1..3).select { |i| (i.to_s * i).size > 1 }.map { |i| "n" + i.to_s }
end

class Integer
  def odd_square
    self * self if odd?
  end
end

# a lambda's body makes no loop: the runtime's methods, which take the same receivers
fallback = lambda do |hh, n|
  e = []
  [(1..n).sum { |i| i * 3 }, (1..n).count { |i| i.odd? }, (2..n).each_with_index { |x, i| e << x * i }, e,
   (1..n).each_with_object([]) { |i, a| a << -i }, hh.select { |k, v| hh.delete(k); true }, hh,
   hh.reject { |k, v| hh[k + 1] = v; false }.size, (1..n).map { |i| i + 1 }, { 1 => 2 }.sum { |k, v| k + v }]
end

h = { 1 => 2, 3 => 4 }
r = []
r << fallback.call({ 1 => 2, 3 => 4 }, 4)
r << hash_ops(h) << hash_ops({}) << hash_exits(h) << hash_return(h) << hash_return({ 1 => 2 }) << hash_mutate
r << range_ops(5) << range_ops(0) << range_exits(6) << range_return(5) << range_return(2) << raises(h)
r << nested({ 1 => 2, 2 => 3, 3 => 1 }) << strings(h)
r << (1..4).map { |i| i.odd_square } << { 5 => 1 }.map { |k, v| k.odd_square }
r
