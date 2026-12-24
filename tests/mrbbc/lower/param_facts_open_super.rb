# PARAM_FACTS: super reaches a method of the name with other arguments, an alias by another name, and allocate, a second
# initialize or a subclass leaves out what initialize sets.
class A
  attr_accessor :x
  def initialize = @x = [1]
  def take(a) = a.is_a?(A)
  def other(a) = a.is_a?(A)
  alias again other
end
class B < A
  def take(a) = [super(1), a.is_a?(A)]
end
p A.new.take(A.new), B.new.take(A.new), A.new.other(A.new), A.new.again(2)
def unset(a) = a.x.nil?
def unset_c(a) = a.y.nil?
def unset_d(a) = a.z.nil?
class C
  attr_accessor :y
  def initialize = @y = 1
end
class C
  def initialize; end
end
class D
  attr_accessor :z
  def initialize = @z = 3
  def bare = @z.nil?
end
p unset(A.new), unset_c(C.new), unset_d(D.new)
p unset_d(D.allocate), D.allocate.bare, D.new.bare
