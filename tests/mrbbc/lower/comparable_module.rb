# Comparable of a program's class: < <= > >= and == from <=>, between?, a <=> that answers nil (false for ==, ArgumentError
# for the relations, with CRuby's rb_cmperr operand text), the same object, a Float answer, and a class that defines its own <.
class V
  include Comparable
  attr_reader :n
  def initialize(n) = @n = n
  def <=>(o) = o.is_a?(V) ? n <=> o.n : nil
end
class F
  include Comparable
  def initialize(x) = @x = x
  def <=>(o) = @x - o.instance_variable_get(:@x)
end
class Own
  include Comparable
  def <=>(o) = 0
  def <(o) = :own
end
class Plain
  def <=>(o) = 0
end
a = V.new(1)
b = V.new(2)
msg = ->(&blk) { begin; blk.call; rescue ArgumentError => e; e.message; end }
r = [a < b, a <= b, a > b, a >= b, a == V.new(1), a == b, a != b, a == a, a == 3, a.between?(a, b), b.between?(a, a),
 msg.call { a < 3 }, msg.call { a >= nil }, msg.call { a > "x" }, msg.call { a <= :s }, msg.call { a < 2.5 },
 F.new(1.5) < F.new(2.5), F.new(2) == F.new(2), Own.new < Own.new, Own.new <= Own.new, Own.new == Own.new, Plain.new.is_a?(Comparable),
 a.is_a?(Comparable), V.include?(Comparable), V.ancestors.include?(Comparable)]
# clamp of a program's Comparable class: min, max or itself, a range, a Float <=>, a nil <=>, and a class without Comparable
c = V.new(3)
r += [c.clamp(a, b).n, a.clamp(b, V.new(5)).n, V.new(9).clamp(a, b).n, b.clamp(a, V.new(3)).n, c.clamp(a..V.new(2)).n,
 c.clamp(nil, b).n, c.clamp(V.new(4), nil).n, F.new(5).clamp(F.new(1), F.new(3)).instance_variable_get(:@x),
 msg.call { c.clamp(V.new(5), V.new(1)) }, msg.call { c.clamp(a, 7) }, msg.call { c.clamp(a...b) },
 (begin; Plain.new.clamp(Plain.new, Plain.new); rescue NoMethodError => e; e.class; end)]
r
