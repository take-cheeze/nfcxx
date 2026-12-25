# frozen_string_literal: false

# singleton_class.send(:ruby2_keywords, name) beside a define_method of a computed name
class Rl
  def self.sc = singleton_class.send(:ruby2_keywords, *[:a1])
  def self.a1(*a) = b1(*a)
  def self.b1(x, k: 0) = [x, k]
  def self.mk(name)
    singleton_class.define_method(name) { |*args| b1(*args) }
    singleton_class.send(:ruby2_keywords, name)
  end
end
Rl.sc
Rl.mk(:zeta)
p Rl.a1(1, k: 2), Rl.zeta(3, k: 4)

class A
  singleton_class.define_method(:foo) { |*a| a }
  singleton_class.send(:ruby2_keywords, :foo)
end
p A.foo(1, a: 2)
module M9; def self.x(*a) = tgt(*a); def self.tgt(*a, **k) = [a, k]; singleton_class.send(:ruby2_keywords, :x); end
p M9.x(1, b: 2)
