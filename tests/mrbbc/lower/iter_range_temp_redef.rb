# ITER_RANGE_TEMP against a program that redefines Range#each: the site is not the builtin's, so the Range is made and the
# call takes the program's method, which sees the object.
class Range
  def each
    yield first
    yield self.class
    :mine
  end
end
def run(a, b)
  out = []
  r = (a..b).each { |x| out << x }
  [r, out]
end
def excl(a, b)
  out = []
  (a...b).each { |x| out << x }
  out
end
out = []
out << [run(1, 3), run(3, 1), excl(1, 3)]
out
