# Comparisons before a jump whose operator is the program's: on its own classes, reopened core classes, and one defined late
class Box
  attr_reader :v
  def initialize(v) = @v = v
  def <(o) = o.is_a?(Box) ? v < o.v : nil
  def ==(o) = o.is_a?(Box) && v == o.v ? :same : false
end

class Array
  def <(o) = size < o.size
end

def lt(a, b)
  return :lt if a < b
  :not
end

def eq(a, b)
  a == b ? :eq : :ne
end

def zero(a)
  return :zero if a == 0
  :other
end

p lt(Box.new(1), Box.new(2)), lt(Box.new(2), Box.new(1)), lt(Box.new(1), 3)
p eq(Box.new(1), Box.new(1)), eq(Box.new(1), 1), zero(Box.new(0)), zero(0), zero(0.0), zero(1)
p lt([1], [1, 2]), lt([1, 2], [1]), lt("a", "b"), lt(1, 2), lt(2, 1), lt(1, 1.5)
begin
  lt(nil, 1)
rescue NoMethodError => e
  p e.class
end
class NilClass
  def <(o) = true
end
p lt(nil, 1), lt(3, 2)

# (a callee that answers for the jump, redefined between two calls)
def ok?(x)
  return true if x == 1
  return nil if x == 2
  false
end

def ask(x)
  if ok?(x) then :yes else :no end
end
p ask(1), ask(2), ask(3)
def ok?(x) = x == 2
p ask(1), ask(2), ask(3)
