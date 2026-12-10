# The send site's cache of a checked count (mrbbc_find_ic): one site called with splats of other counts still checks each
# count, a define_method body, an alias and an accessor still get their entry state on a hit, and Array#<< on a frozen Array
# and past an Array's room (its fast path). (Integer#[] is int_bitref.rb.)
class P
  def two(a, b) = a + b
  def opt(a, b = 10) = a + b
  define_method(:dm) { |x| x * 2 }
  alias two_alias two
  attr_accessor :v
end

def call_two(o, args) = o.two(*args)
def call_opt(o, args) = o.opt(*args)
def call_alias(o, args) = o.two_alias(*args)

o = P.new
r = []
r << call_two(o, [1, 2]) << call_two(o, [3, 4])
r << (begin; call_two(o, [1]); rescue ArgumentError => e; e.message; end)
r << call_two(o, [5, 6])
r << (begin; call_two(o, [1, 2, 3]); rescue ArgumentError => e; e.message; end)
r << call_opt(o, [1]) << call_opt(o, [1, 2]) << call_opt(o, [1])
r << (begin; call_opt(o, []); rescue ArgumentError => e; e.message; end)
3.times { |i| r << o.dm(i) }
3.times { |i| r << call_alias(o, [i, i]) }
3.times { |i| o.v = i; r << o.v }
a = [1].freeze
r << (begin; a << 2; rescue FrozenError; :frozen; end)
r << (begin; a.push(2); rescue FrozenError; :frozen_push; end)
b = []
100.times { |i| b << i }
r << b.size << b.last << b[50]
r
