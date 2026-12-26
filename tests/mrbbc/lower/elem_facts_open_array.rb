# ELEM_FACTS: Array's own methods are not the ones that run.
class A
  def name = "A"
end

class Array
  def second = self[1]
  def [](i) = i == 0 ? "zero" : first
end

class Box
  attr_reader :a
  def initialize = @a = [A.new, A.new]
  def zero = @a[0]
  def at(i) = @a[i]
end

b = Box.new
p b.a.length, b.at(1).name
b.at(1).name
