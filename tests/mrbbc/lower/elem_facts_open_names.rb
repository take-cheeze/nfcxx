# ELEM_FACTS: a writer of Array called by a name that is a value.
class A
  def name = "A"
end

class B
  def name = "B"
end

class Box
  attr_reader :a
  def initialize = @a = [A.new]
  def first = @a[0].name
end

b = Box.new
puts b.first
b.a.clear
[B.new].inject(b.a, :<<)
puts b.first
b.first
