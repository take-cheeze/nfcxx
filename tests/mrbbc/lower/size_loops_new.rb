# The size build's shared loop (mrbbc_it_run) and new (mrbbc_new_site): break, return, next, a raise, nesting, a Float
# upvar, a receiver with its own each, and the builtin classes' new.
class Own
  def initialize(a, b = 2) = @v = [a, b]
  def each = @v.each { |x| yield x }
end

class Plain
  def initialize = nil
end

class Bare; end

class Raises
  def initialize = raise(ArgumentError, "no")
end

def first_over(ary, n)
  ary.each { |x| return x if x > n }
  nil
end

def nested(ary)
  ary.each { |r| r.each { |x| return [r, x] if x == 3 } }
  :none
end

def total(ary)
  t = 0.5
  ary.each { |x| t += x * 0.5 }
  t
end

def pairs(h) = h.map { |k, v| [v, k] }

r = []
r << first_over([1, 5, 9], 4) << first_over([1], 4) << nested([[1, 2], [2, 3]]) << nested([]) << total([1, 2, 3])
r << [1, 2, 3].each { |x| break x * 10 if x == 2 } << [4, 5].each { |x| x } << pairs({a: 1, b: 2})
r << [1, 2, 3, 4].select { |x| next false if x == 2; x.even? } << [1, 2, 3].reject { |x| x > 1 } << 3.times.to_a
r << [3, 4].each_with_index { |x, i| r << [x, i] }.size << [1, 2, 3].inject { |a, b| a * b } << [1, 2].inject(5) { |a, b| a + b }
r << [1, 2].any? { |x| x > 1 } << [1, 2].all? { |x| x > 1 } << [1.5, 2.5].sum { |x| x } << (1..4).each { |x| break x if x > 2 }
got = []
Own.new(7).each { |x| got << x }
Own.new(8, 9).each { |x| break got << -x }
1.upto(3) { |i| got << i }
3.downto(2) { |i| got << i }
r << got
r << (begin; [1].each { |x| raise "in #{x}" }; rescue => e; e.message; end)
r << Array.new << Array.new(2) << Array.new(2, 0) << Hash.new(4)[:x] << Class.new(Own).new(1).class.superclass
r << Plain.new.class << Bare.new.class << Object.new.class << String.new("s") << (Raises.new rescue $!.message)
r << (Bare.new(1) rescue $!.class) << (Own.new rescue $!.message) << (5.new rescue $!.class)
r
