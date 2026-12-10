# A SETIV site whose cell holds an object (the lowering writes a hit inline, mrb_lower.cpp's emit_setiv): freezing the object
# leaves no hit, so the next write from the same site is a FrozenError, and the object keeps its value. An object frozen
# with no instance variable yet, and a second object at the same site, are written as usual.
class C
  def initialize; @n = 0; end
  def bump(k) = (@n = @n + k)
  attr_reader :n
end

c = C.new
r = []
3.times { |i| c.bump(i) }
r << c.n
c.freeze
r << (begin; c.bump(10); rescue FrozenError; :frozen; end)
r << c.n
d = C.new
3.times { d.bump(5) }
r << d.n
class E
  def set(v) = (@v = v)
end
e = E.new.freeze
r << (begin; e.set(1); rescue FrozenError; :frozen_empty; end)
r
