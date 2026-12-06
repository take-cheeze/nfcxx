# instance_exec(args) { } and class_exec/module_exec/class_eval with a block value or arguments (CRuby's run: the pinned
# mruby has no instance_exec or class_exec). The block runs with the receiver as self and gets the call's arguments; a def in
# a literal instance_exec or instance_eval block is a singleton method of the receiver; a break is the call's value.
class Box
  def initialize(v)
    @v = v
  end

  def run(*xs, &b) = instance_exec(*xs, &b)
  def pair(&b) = instance_exec(1, 2, &b)
  def self.setup(&b) = class_eval(&b)
  def self.setup_with(*a, &b) = class_exec(*a, &b)
end

box = Box.new(3)
other = Box.new(100)
sum = box.instance_exec(4, 5) { |a, b| @v + a + b }
lam_like = proc { |a| [@v, a] }
rebound = [box.instance_exec(7, &lam_like), other.instance_exec(8, &lam_like), lam_like.call(0)]
splat = box.run(1, 2, 3) { |*a| a.sum + @v }
broke = box.pair { |a, b| break a + b + @v }
nexted = box.instance_exec(9) { |x| next x * @v }
box.instance_exec(10) do |base|
  def plus(y) = y + @v
  @base = base
end
Box.instance_eval do
  def made(v) = new(v)
end
klass_val = Box.class_eval(&proc { |m| [self, m] })
mod_exec = Box.module_exec(1, 2) { |a, b| [self, a + b] }
Box.setup { attr_accessor :tag }
box.tag = :t
setup_with = Box.setup_with(3) { |x| [self, x * 2] }
anon = Class.new(Box)
anon_ok = anon.tap { |k| k.class_eval(&lam_like) }.equal?(anon)
not_mod = begin
  5.class_eval(&lam_like)
rescue NoMethodError => e
  e.class
end
gc = (1..20).map { |i| Box.new(i).instance_exec(i) { |j| [@v * j].map { |w| w + 1 } }.first }.sum
r = [sum, rebound, splat, broke, nexted, box.plus(1), other.respond_to?(:plus), Box.made(6).instance_exec { @v },
 klass_val, mod_exec, box.tag, setup_with, anon_ok, not_mod, gc]
r
