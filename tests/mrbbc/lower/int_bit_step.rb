# Integer#[] of two small Integers and step's small Integers are answered on the words; the other operands (a bit past the
# word, a negative one, a large Integer, a Float limit or step, the last value before the largest) take the general way.
# (int_bit_step.want is CRuby's output: the reference mruby has no Integer#[].)
def bit(x, n) = x[n]
p (0..9).map { |n| bit(0x155, n) }, bit(-1, 70), bit(5, 64), bit(5, 63), bit(-5, 63), bit(5, -1), bit(1 << 61, 61)
p bit(2**40 + 1, 40), bit(-2, 0), bit(-2, 1)

def steps(a, b, by)
  out = []
  a.step(b, by) { |i| out << i }
  out
end
p steps(341, 373, 8), steps(1, 10, 3), steps(10, 1, -3), steps(5, 5, 1), steps(6, 5, 1), steps(5, 6, -1)
p steps(1, 2, 0.5), steps(1.0, 2.0, 1), steps(0, 2.5, 1)
big = 4611686018427387903
p steps(big - 2, big, 1), steps(big - 1, big + 2, 1), steps(-big, -big - 3, -1)
n = 0
3.step(40, 8) do |i|
  next if i == 11
  break if i > 30
  n += i
end
p n
p 1.step(7, 2).to_a
:done
