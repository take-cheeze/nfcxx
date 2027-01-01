# A program that gives core classes operators, an each and a map of its own: INT_OPS, NIL_ARITH, ITER_PARAMS and MAP_SITES
# rely on none of them.
class Integer
  def &(o) = "and"
end
class NilClass
  def +(o) = "nil plus"
end
class Range
  def each
    yield "own each"
    self
  end
end
class Array
  def map
    ["own map"]
  end
end
class H
  def initialize
    a = 12
    @x = a & 10
    b = [1]
    @y = b[3] + 1
    (0..3).each { |i| @z = i }
    @m = [1, 2].map { 7 }
  end
  def show
    p @x + "!", @y + "?", @z + "?", @m[0] + "."
  end
end
H.new.show
