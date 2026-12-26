# PARAM_FACTS: a method also called by a name that is a literal Symbol or String takes what those calls pass.
class A
  attr_accessor :x, :y
  def initialize
    @x = [1]
    @y = [1]
  end
end

class T
  def size_of(a) = a.is_a?(A) ? a.x.size : a.to_s
  def twice(a) = a.is_a?(A)
  def named(a) = a.is_a?(A)
  def pair(a, b) = a.is_a?(A) ? b : [a, b]
end

t = T.new
p t.size_of(A.new), t.twice(A.new), t.named(A.new), t.pair(A.new, 1)
p t.send(:size_of, 3)
p t.method(:twice).call(4)
p t.send("named", 5)
p t.public_send(:pair, 6, 7)
p [1, 2].map(&t.method(:size_of))
a = A.new
a.x = [2]
a.y = [3]
a.send(:x=, nil)
p a.x.nil?
a.public_send("y=", "s")
[a.y.nil?, a.y]
