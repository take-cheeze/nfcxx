# private_constant (CRuby's; the pinned mruby has none, see the .want, which is CRuby's run): the constants stay readable
# without a scope in the class, its methods, a nested class and a subclass; a read with an explicit scope (self::X, Foo::X,
# Sub::X) is a NameError naming the class that has the constant, a class nested in the body can be made private too, and the
# other constants stay public. The call gives the class.
class Foo
  A = 1
  B = 2
  C = 3
  class Inner
    def g = A
  end
  R = private_constant :A, "B"
  private_constant :Inner
  def self.read = [A, B, Inner.new.g]

  def self.scoped
    self::A
  rescue NameError => e
    e.message
  end
end

class Sub < Foo
  def self.s = A
end

def try
  yield
rescue NameError => e
  e.message
end

[Foo.read, Foo.scoped, Sub.s, Foo::R, Foo::C, try { Foo::B }, try { Sub::A }, try { Foo::Inner }]
