# Proc#curry, >> and <<
class Adder
  def call(x)
    x + 100
  end
end
def add(a, b)
  a + b
end
def caught
  yield
rescue StandardError => e
  [e.class.name, e.message]
end
sum = lambda { |a, b, c| a + b + c }.curry
inc = proc { |x| x + 1 }
dbl = lambda { |x| x * 2 }
[
  sum[1][2][3], sum[1, 2][3], sum.(1).(2, 3), sum.lambda?, sum[1].lambda?, proc { |a, b| [a, b] }.curry[1][2],
  proc { |a, b| [a, b] }.curry(3)[1][2][3], lambda { |*a| a }.curry(2)[1][2], lambda { |a, b = 5| [a, b] }.curry[1],
  lambda { |*a| a }.curry[], method(:add).curry[3][4], caught { lambda { |a, b| }.curry(3) },
  caught { lambda { |a, b = 1| }.curry(0) }, caught { lambda { |a, b| }.curry[1][2, 3] },
  (inc >> dbl).call(3), (inc << dbl).call(3), (inc >> Adder.new).call(1), (inc << Adder.new).call(1), (method(:add) >> inc).call(1, 2),
  (inc >> dbl).lambda?, (dbl >> inc).lambda?, [1, 2].map(&(inc >> dbl)), caught { inc >> 5 }, caught { inc << nil },
  [inc, dbl, inc].inject(:>>).call(1)
]
