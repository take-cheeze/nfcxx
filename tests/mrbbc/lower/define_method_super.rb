# super(args) in a define_method body is the superclass method of the defined name, from the class define_method defined it
# on (CRuby's; mrbbc_dm_super): in the body and in blocks of it, through an alias (which still looks up the defined name),
# for define_singleton_method of a class and of an object, in a module (the next of self's ancestors), for initialize, from
# a body made in blocks of a class body (one body for several names), and through a Method object. A body made in a method
# passes that method's block to the super (CRuby's; the pinned mruby passes none).
class Base
  def size(x) = x + 1
  def tag(x) = "Base#{x}"
  def each_of(x) = [x, :base]
  def pass(x) = block_given? ? yield(x) : :noblk
  def self.kind(v) = "Base.kind#{v}"
  def initialize(*a)
    @args = a
  end
  attr_reader :args
end
module Loud
  define_method(:tag) { |x| "Loud" + super(x) }
end
class Derived < Base
  include Loud
  define_method(:size) { |x| super(x) * 10 }
  alias_method :size2, :size
  define_method(:tag) { |x| "Derived" + super(x) }
  define_method(:each_of) { |x| [1, 2].map { |i| [i].map { |j| super(x + j) } } }
  %i[pass].each { |n| define_method(n) { |x, &b| super(x, &b) } }
  define_singleton_method(:kind) { |v| "Derived." + super(v) }
  define_method(:initialize) { |a, b| super(a, b, :extra) }
end
def make_pass(cls)
  cls.define_method(:pass) { |x| super(x) }
end
class Passer < Base; end
make_pass(Passer) { |v| v * 1000 }
o = Base.new
def o.size(x) = x * 3
o.define_singleton_method(:tag) { |x| "single" + super(x) }
d = Derived.new(1, 2)
m = d.method(:size)
r = [d.size(1), d.size2(2), d.tag(3), d.each_of(4), d.pass(5) { |v| v + 100 }, d.pass(6), Derived.kind(7), d.args]
r << o.tag(8) << o.size(2) << m.call(3) << Passer.new.pass(2) << Passer.new.pass(3) { |v| v }
r
