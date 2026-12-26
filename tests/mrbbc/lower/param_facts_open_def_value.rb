# PARAM_FACTS: the value of a def, or of an attr_accessor, is its name.
class A
  attr_accessor :x
  def initialize = @x = [1]
end
class B
  NAMES = attr_accessor :v, :w
  def initialize
    @v = [1]
    @w = [1]
  end

  FIRST = def first(a) = a.is_a?(A)
  private def second(a) = a.is_a?(A)
  def call_second = [second(A.new), [1, 2].inject(&:+)]
end
p [B.new.first(A.new), B.new.call_second]
p B::FIRST, %i[first].include?(B::FIRST)
b = B.new
b.v = [2]
b.w = [3]
p b.v.nil?, [B.new].map(&B::NAMES[2])
B::NAMES
