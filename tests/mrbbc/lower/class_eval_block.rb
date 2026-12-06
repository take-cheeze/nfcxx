# class_eval, module_eval, class_exec and module_exec with a literal block, on a program class or module constant or on
# self in a class body: the block runs with the receiver as self (CRuby's), so a def in it is a method of the receiver
# (with the block's own default visibility), super in it starts at the receiver's superclass, define_method and attr_* are
# the receiver's, and the call's value is the block's. A constant in the block and in its methods resolves lexically (the
# block keeps its cref, CRuby's), not in the receiver.
X = :top
class Base
  Y = :base_y
  def size = 1
end
class A < Base
  X = :a
  Z = :az
end
module Mixin
end
class B
  X = :b
  A.class_eval do
    def m = X
    def consts = [(Z rescue :no_z), (Y rescue :no_y)]
    def size = super + 10
    private
    def hidden = :h
    public
    def reveal = hidden
    attr_reader :seen
    define_method(:dm) { X }
  end
  VALUE = A.class_exec(5) { |v| [v * 2, X] }
  class_eval do
    def own = :own
  end
  Mixin.module_eval do
    module_function
    def mf = :mf
  end
end
A.class_eval { def self.make = new }
broken = A.class_eval { break :broke }
a = A.new
r = [a.m, a.size, a.reveal, (a.hidden rescue $!.class), a.seen, a.dm, B::VALUE, B.new.own, Mixin.mf]
r << A.make.class << (A.new.make rescue $!.class) << broken << A.module_eval { self } << a.consts
r
