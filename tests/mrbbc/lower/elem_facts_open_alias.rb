# ELEM_FACTS: an Array written through a name the facts lose (a block's parameter, a Hash, an outer local, a method of any caller).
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

def put(x) = x[0] = B.new

b = Box.new
puts b.first
[b.a].each { |x| x[0] = B.new }
puts b.first

b = Box.new
h = { a: b.a }
h[:a][0] = B.new
puts b.first

b = Box.new
held = b.a
1.times { held[0] = B.new }
puts b.first

b = Box.new
c = [1, b.a].last
c.unshift(B.new)
puts b.first

b = Box.new
put(b.a)
put({})
puts b.first

b = Box.new
b.a.tap { |x| x.clear }.push(B.new)
puts b.first
b.first
