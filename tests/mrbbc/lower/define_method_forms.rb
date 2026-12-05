# define_method on a receiver, through send and public_send with the literal name, of a lambda and of a block value, and in
# a `class << self` body (a singleton method of the class); the call's value is the name's Symbol
class Reg
  def self.register(klass, name, &body)
    klass.public_send(:define_method, name, &body)
  end
  class << self
    %i[small large].each_with_index { |s, i| define_method(s) { |x| x * (i + 1) } }
    define_method(:twice) { |x| __send__(:small, x) + __send__(:large, x) }
  end
end
class Item
  attr_reader :n
  def initialize(n)
    @n = n
  end
end
sym = Item.define_method(:double) { @n * 2 }
Item.send(:define_method, :plus) { |k| @n + k }
Item.__send__(:define_method, :lam, ->(a, b) { [n, a, b] })
Reg.register(Item, :reg) { |x = 1| [:reg, n, x] }
it = Item.new(5)
r = [sym, it.double, it.plus(3), it.lam(1, 2), it.__send__(:reg), it.__send__(:reg, 7), Reg.twice(10), Reg.__send__(:small, 4)]
r << Reg.respond_to?(:large) << Item.new(1).respond_to?(:double)
r
