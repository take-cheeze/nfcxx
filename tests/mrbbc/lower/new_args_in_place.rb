# Klass.new passes its registers as initialize's arguments: the instance, not initialize's value, is the result, with one,
# two and more arguments, a subclass of Hash, an initialize that raises, and news nested in arguments.
class P
  attr_reader :a, :b
  def initialize(a, b = 0)
    @a = a
    @b = b
    :not_the_value
  end
  def to_a = [a, b]
end
class Q < P
  def initialize(a, b, c)
    super(a, b + c)
    nil
  end
end
class R
  def initialize(x) = x.negative? ? raise(ArgumentError, "neg") : (@x = x)
  def x = @x
end
class H < Hash
  def initialize(k)
    super()
    self[k] = k.to_s
  end
end

def run
  ps = (1..3).map { |i| P.new(i, P.new(i * 10).a) }
  q = Q.new(1, 2, P.new(3, 4).b)
  r = begin; R.new(-1); rescue ArgumentError => e; e.message; end
  [ps.map(&:to_a), q.to_a, q.is_a?(P), R.new(5).x, r, H.new(:k), P.new(7).to_a]
end
run
