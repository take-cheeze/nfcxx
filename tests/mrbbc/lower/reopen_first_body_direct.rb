class Base
  def inherited_m
    10
  end
end

class Foo < Base
  attr_reader :x

  def initialize(x)
    @x = x
  end

  def first_m
    @x + 1
  end

  def call_first(other)
    other.first_m + other.x
  end

  def call_second(other)
    other.second_m
  end

  def call_inherited(other)
    other.inherited_m
  end

  def call_self_first
    first_m + x
  end
end

def check_proven
  f = Foo.new(5)
  b = MixBar.new
  [f.first_m, f.x, f.inherited_m, f.call_self_first, b.inherited_m]
end

class MixBar < Base
  def call_inherited(other)
    other.inherited_m
  end
end

f = Foo.new(5)
b = MixBar.new
r1 = f.call_first(f)
r2 = f.call_inherited(f)
r3 = b.call_inherited(b)
r4 = begin
  f.call_second(f)
rescue NoMethodError
  -1
end

module OverrideM
  def inherited_m
    99
  end
end

class Foo
  def second_m
    @x + 2
  end
end

class MixBar
  include OverrideM
end

[r1, r2, r3, r4, f.call_second(f), b.call_inherited(b), f.call_first(f), check_proven]
