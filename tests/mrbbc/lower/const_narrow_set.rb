# CONST_NARROW: a const_set or remove_const of a literal name leaves only the constants of that name, and the ones read through
# them, as lookups: every read here follows the change, and KEPT stays a static one.
X = 1
module Lib
  E = 2
end
Y = "old".freeze
KEPT = 40

class Box
  V = 2
  def v = V
end

module Out
  class Inner
    D = 7
    def d = D
  end
  def self.x = X
  def self.y = Y == "old"
  def self.kept = KEPT + 2
  # the core's, read by a path from the top: replaced below
  def self.core = [::X, ::Lib::E, Lib::E]
end

class Base
  W = 10
end
class Derived < Base
  def w = W
end

def snap
  [Out.x, Out.y, Out.kept, Derived.new.w, Box.new.v, Out::Inner.new.d, Out::Inner::D, KEPT, Out.core]
end

r = [snap]
Object.__send__(:remove_const, :X)
Object.const_set(:X, 2)
Object.__send__(:remove_const, :Y)
Object.const_set("Y", "new")
Derived.const_set(:W, 11)
Box.__send__(:remove_const, :V)
Box.const_set(:V, 3)
r << snap
Object.__send__(:remove_const, :Lib)
lib = Module.new
lib.const_set(:E, 99.5)
Object.const_set(:Lib, lib)
r << snap
Out.const_set(:X, 100)
r << snap
Out.__send__(:remove_const, :X)
old = Out::Inner.new
Out.__send__(:remove_const, :Inner)
Out.const_set(:Inner, Class.new { def d = 70 })
r << [Out.x, old.d, Out::Inner.new.d, KEPT, Out.kept]
r
