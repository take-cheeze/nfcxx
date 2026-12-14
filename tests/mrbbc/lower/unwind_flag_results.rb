# Calls whose result carries the pending exit (a raise or a block's break inside them): a send of a name that is both a
# program method and a builtin, a shared initialize, and ===, is_a? and respond_to?.
class Box
  def initialize(n)
    raise ArgumentError, "neg" if n < 0
    @n = n
  end
  def size = @n
  def first
    [1, 2].each { |x| return x * 10 if x == @n }
    raise IndexError, "none"
  end
end
class Pair
  def initialize(a, b)
    @a = a
    @b = b
  end
  def size = @a + @b
end
class Matcher
  def ===(o) = o.is_a?(Integer) ? raise(TypeError, "int") : o == :m
end

def sizes(xs) = xs.map { |x| x.size }
def firsts(xs) = xs.map { |x| begin; x.first; rescue IndexError => e; e.message; end }
def made(n) = begin; Box.new(n).size; rescue ArgumentError => e; e.message; end
def which(v)
  case v
  when Matcher.new then :matched
  else :other
  end
rescue TypeError => e
  e.message
end

def run
  [sizes([[1, 2, 3], "ab", Box.new(4), Pair.new(1, 2), { a: 1 }]),
   firsts([Box.new(2), Box.new(1), Box.new(3), [7, 8]]),
   made(5), made(-1),
   which(:m), which(:x), which(1),
   Box.new(1).respond_to?(:size), Pair.new(1, 1).is_a?(Pair), Pair.new(1, 1).respond_to?(:first)]
end
run
