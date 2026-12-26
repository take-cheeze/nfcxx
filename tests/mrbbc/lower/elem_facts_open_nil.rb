# ELEM_FACTS: nil answers a method of the items' name, through Object and through NilClass.
class A
  def name = "A"
  def kind = "a"
end

class Object
  def kind = "object"
end

class NilClass
  def name = "nil"
end

class Box
  attr_accessor :a, :b
  def initialize = @a = [A.new]
  def name(i) = @a[i].name
  def kind(i) = @a[i].kind
end

b = Box.new
p b.name(0), b.name(1), b.kind(0), b.kind(1), b.b.name, b.b.kind
b.name(0)
