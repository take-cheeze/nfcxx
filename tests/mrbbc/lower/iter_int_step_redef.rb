# ITER_RANGE_STEP next to a program's own Integer#step: the loop in the caller asks for the name first, and the call runs.
class Integer
  def step(lim, by = 1)
    yield self * 1000 + lim + by
    :mine
  end
end
def f
  out = []
  r = 1.step(3) { |x| out << x }
  r2 = 2.step(9, 4) { |x| out << x }
  [out, r, r2]
end
p f
