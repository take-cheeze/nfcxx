# PACKED_DIRECT with methods that take a member's place, a name each: an object's singleton method, the class opened again, a
# module it includes, a subclass's reader, and a private member. Only `free` is read in place.
P = Struct.packed(one: :u32, two: :u32, mod: :u32, sub: :u32, hid: :u32, free: :u32)
class P
  def two = 99
  private :hid
  def see = hid
end
module M
  def mod = 5
end
class P
  include M
end
class Q < P
  def sub = 77
end
a = P.new(1, 2, 3, 4, 5, 6)
b = P.new(1, 2, 3, 4, 5, 6)
q = Q.new(1, 2, 3, 4, 5, 6)
def b.one = 1000
r = []
[a, b, q].each do |o|
  hid = begin
    o.hid
  rescue NoMethodError
    :private
  end
  r << [o.one, o.two, o.mod, o.sub, hid, o.see, o.free]
end
r << (a.free = 9) << a.free << a.to_a
