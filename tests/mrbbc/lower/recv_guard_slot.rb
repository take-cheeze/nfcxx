# RECV_GUARD's accessor arms read and write the slot of the class the guard found (IVAR_DIRECT): a variable that is unset, a
# Float, one past the slots an early object has, a frozen receiver, a subclass that orders its layout otherwise, and a
# module's accessor on two classes.
module Tagged
  attr_accessor :tag
end
class Item
  include Tagged
  attr_accessor :name, :count, :late
  attr_reader :rate
  def initialize(name, count)
    @name = name
    @count = count
  end
  def rate! = @rate = @count * 0.25
end
class Box < Item
  attr_accessor :lid
  def initialize(lid)
    @lid = lid
    @count = 7
    @name = :box
  end
end
class Other
  include Tagged
  attr_accessor :count
end
def read(o) = [o.name, o.count, o.late, o.rate, o.tag]
def write(o, v)
  o.count = v
  o.late = [v]
  o.tag = o.count
end
def bump(o) = o.count += 1
def half(o) = o.rate * 0.5 + o.count
def tags(a, b) = [a.tag, b.tag, a.count, b.count]
a = Item.new("a", 3)
b = Box.new(:lid)
o = Other.new
r = [read(a), read(b), a.rate!, b.rate!, read(a), read(b), half(a), half(b)]
r << write(a, 1) << write(b, 2.5) << read(a) << read(b) << bump(a) << bump(b) << read(b)
o.tag = 9
o.count = 4
r << tags(a, o) << tags(o, b)
a.freeze
r << (begin; write(a, 5); rescue => e; e.class; end) << a.count
b.late = nil
r << b.late
r << a.dup.name << read(a)
r
