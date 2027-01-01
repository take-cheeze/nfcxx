# ATTR_SITE: a send of no argument whose name the program has a reader for reads the variable's slot in place once the
# site's cell has learnt the receiver's class. One site (rx) sees, in turn, everything that must end the cell's answer:
# another object of the class, another class, a subclass, an overriding subclass, a singleton method, an extended module, a
# class reopened with a method of the name, a writer, an unset member, a reader made private and one undefined; rf is a
# Float operator's site, which takes an unboxed Float as it is.
P = Struct.new(:x, :y)
Q = Struct.new(:x, :y, :z)
Wide = Struct.new(:a1, :a2, :a3, :a4, :a5, :a6, :a7, :a8, :a9, :a10, :a11, :a12, :a13, :a14, :a15, :a16)
F = Struct.new(:f)

class A
  attr_reader :x
  attr_accessor :f

  def initialize(x)
    @x = x
    @f = 1.5
  end

  def grow
    @late = :late
  end
end

class B < A
end

class C < A
  def x
    [:c, super]
  end
end

module M
  def x
    :m
  end
end

def rx(o)
  o.x
end

def rf(o)
  o.f + 1.0
end

def rw(o)
  o.a16
end

r = []
p1 = P.new(1, 2)
p2 = P.new(3, 4)
q = Q.new(5, 6, 7)
3.times { r << rx(p1) << rx(p2) }
3.times { r << rx(q) << rx(p1) }
a = A.new(10)
b = B.new(11)
c = C.new(12)
3.times { r << rx(a) << rx(b) << rx(c) }
# a singleton method on one object of the cell's class
p3 = P.new(8, 9)
r << rx(p3) << rx(p1)
def p3.x
  :single
end
r << rx(p3) << rx(p1) << rx(p3) << rx(p2)
# an extended module
p4 = P.new(20, 21)
r << rx(p4)
p4.extend(M)
r << rx(p4) << rx(p1) << rx(p4)
# the class reopened with a method of the name
3.times { r << rx(q) }
class Q
  def x
    :reopened
  end
end
r << rx(q) << rx(Q.new(1, 2, 3)) << rx(p1)
# a writer, an unset member, false and nil
p5 = P.new
r << rx(p5)
p5.x = 99
r << rx(p5)
p5.x = false
r << rx(p5)
p5.x = nil
r << rx(p5)
# a variable set after the object was made
a.grow
r << rx(a)
# Floats: an unboxed one in a slot, an Integer and a String in the same member
f = F.new(2.5)
3.times { r << rf(a) << rf(f) }
f.f = 2
a.f = 0.25
r << rf(f) << rf(a)
f.f = "s"
begin
  rf(f)
rescue NoMethodError, TypeError => e
  r << e.class
end
# member names past the fourteenth
w = Wide.new(1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16)
3.times { r << rw(w) }
w.a16 = :set
r << rw(w)
# a collection between two reads
junk = []
2000.times { |i| junk << [i.to_s] }
GC.start
r << rx(p1) << rx(a) << rw(w) << junk.size
# the reader made private, then undefined
class B
  private :x
end
begin
  r << rx(b)
rescue NoMethodError
  r << :private
end
r << rx(a)
class P
  undef_method :x
end
begin
  r << rx(p1)
rescue NoMethodError
  r << :undefined
end
r << rx(a) << p1.y
r
