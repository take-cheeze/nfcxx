# The method's block reaches the superclass from a super with arguments, a super() and a bare super, in the method, in its
# blocks at any depth and in a lambda; `&nil` and a block of its own replace it. mruby passes none from a block.
class Base
  def f(x) = block_given? ? yield(x) : :none
  def g = block_given? ? yield(1) : :none
  def initialize(x = 0) = (@x = block_given? ? yield(x) : x)
  attr_reader :x
end
class One < Base
  def f(x) = [1].map { super(x) }
  def g = [1].map { super() }
  def initialize(x) = [1].each { super(x) }
end
class Two < Base
  def f(x) = [1].map { [2].map { super(x) } }
  def g = [super, super(), super(&nil), super { |v| v * 100 }]
end
class Three < Base
  def f(x) = [1].map { [2].map { [3].map { super(x) } } }
  def g
    begin
      raise "x"
    rescue RuntimeError
      super
    end
  end
end
class Bare < Base
  def f(x)
    [1].map { super }
  end
end
class Param < Base
  def f(x, &b)
    b = nil
    [1].map { super(x) }
  end
end
class Lam < Base
  def f(x)
    lambda { super(x) }.call
  end
end
class Early < Base
  def f(x)
    [1, 2].each { return super(x) }
  end
end
module Wrap
  def f(x) = [1].map { super(x) }
end
class Mixed < Base
  prepend Wrap
  def f(x) = [x, block_given?]
end
fs = [One, Two, Three, Bare, Param, Lam, Early, Mixed].map do |k|
  o = k == One ? k.new(3) : k.new
  [o.f(1), o.f(1) { |v| v + 1 }]
end
gs = [One.new(3), Two.new, Three.new].map { |o| [o.g, o.g { |v| v + 1 }] }
[fs, gs, One.new(1).x, One.new(1) { |v| v + 5 }.x]
