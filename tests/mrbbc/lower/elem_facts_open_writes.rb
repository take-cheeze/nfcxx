# ELEM_FACTS: every way of the language to put a value of another class in an Array, each on an Array of its own class's items.
class A
  def name = "A"
  def v = 1
end

class B
  def name = "B"
  def v = 2
end

class Box
  attr_accessor :a
  def initialize = @a = [A.new, A.new]
  def first = @a[0].name
  def second = @a[1].name
  def sum = @a[0].v + @a[1].v
end

def fresh = Box.new
def show(b) = puts("#{b.first} #{b.second} #{b.sum}")

b = fresh; show(b)
b = fresh; b.a[0] = B.new; show(b)
b = fresh; b.a[0, 1] = [B.new]; show(b)
b = fresh; b.a[0], b.a[1] = B.new, A.new; show(b)
b = fresh; b.a.insert(0, B.new); show(b)
b = fresh; b.a.unshift(B.new); show(b)
b = fresh; b.a.prepend(B.new); show(b)
b = fresh; b.a.clear; b.a.push(B.new, A.new); show(b)
b = fresh; b.a.clear; b.a.append(B.new).append(A.new); show(b)
b = fresh; b.a.clear; b.a << B.new << A.new; show(b)
b = fresh; b.a.clear; b.a.concat([B.new, A.new]); show(b)
b = fresh; b.a.replace([A.new, B.new]); show(b)
b = fresh; b.a.fill(B.new); show(b)
b = fresh; b.a.fill { B.new }; show(b)
b = fresh; b.a.map! { B.new }; show(b)
b = fresh; b.a = [B.new, A.new]; show(b)
b = fresh; b.a.clear; b.a.push(*[B.new, B.new]); show(b)
b.first
