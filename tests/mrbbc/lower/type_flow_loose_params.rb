# TYPE_FLOW: the required parameters of a method that also takes optional ones, a rest or keywords
class Pt
  def initialize(x) = @x = x
  def x = @x
end
class Str
  def initialize(s) = @s = s
  def x = @s
end
class User
  def opt(p, k = 2) = p.x * k
  def rest(p, *more) = [p.x, more.size]
  def key(p, scale: 1) = p.x * scale
  def all(p, q, k = nil, *r, flag: false) = [p.x, q.x, k, r, flag]
  def hash_last(p, h) = [p.x, h]
  def only(p, k = 1, *r, z: 0) = p.x + k + r.size + z
end
u = User.new
out = [u.opt(Pt.new(1)), u.opt(Pt.new(2), 3), u.opt(Str.new("a"), 2)]
out << u.rest(Pt.new(3)) << u.rest(Str.new("b"), 1, 2)
out << u.key(Pt.new(4)) << u.key(Pt.new(5), scale: 2) << u.key(Str.new("c"), scale: 3)
out << u.all(Pt.new(6), Str.new("d")) << u.all(Str.new("e"), Pt.new(7), 1, 2, 3, flag: true)
out << u.hash_last(Pt.new(8), a: 1) << u.hash_last(Str.new("f"), { b: 2 })
out << u.only(Pt.new(9)) << u.only(Pt.new(10), 2, 3, z: 4)
args = [Str.new("g"), 5]
out << u.opt(*args)
out << begin
  u.opt
rescue ArgumentError => e
  e.class
end
out
