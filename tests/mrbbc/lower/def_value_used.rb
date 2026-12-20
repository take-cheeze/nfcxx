# A def's symbol is read where the body uses it (an argument, a local, the body's value) and not stored where it is not.
class A
  $seen = []
  def self.note(x) = $seen << x
  def a = 1
  note(def b = 2)
  v = def c = 3
  note v
  def d = 4
  note 5
  list = [def e = 5, def f = 6]
  note list
  def g = 7
  public def h = 8
  def i = 9
end
last = class B
  def x = 1
  def y = 2
end
o = A.new
p $seen
p last
p [o.a, o.b, o.c, o.d, o.e, o.f, o.g, o.h, o.i, B.new.x + B.new.y]
