# singleton_class.prepend(M) written inside a module body or a class body (Module#prepend of a singleton class value, not
# Array#prepend): ActiveSupport's core_ext/enumerable.rb `singleton_class.prepend(M)`.
module Loud
  def hi
    s = super
    "LOUD(" + s + ")"
  end
end
class A
  def self.hi = "A"
  singleton_class.prepend(Loud)
end
module Mod
  def self.hi = "mod"
  singleton_class.prepend(Loud)
end
c = A.singleton_class
c.prepend(Loud) if false
class B < A; end
class C
  def self.hi = "C"
  def self.who = "who"
end
module Pre
  def hi
    s = super
    "pre-" + s
  end
  def who
    s = super
    "pre-" + s
  end
end
module Pre2
  def hi
    s = super
    "pre2-" + s
  end
end
C.singleton_class.prepend(Pre, Pre2)
[A.hi, B.hi, Mod.hi, C.hi, C.who, c.is_a?(Class)]
