# super in a Struct's initialize reaches Struct#initialize, which sets the members from its arguments.
P = Struct.new(:a) do
  def initialize(a)
    super(a * 2)
  end
end
class Q < Struct.new(:a); def initialize(a); super(a * 2); end; end
class Q2 < Q; def initialize(a, b); super(a + b); @x = 1; end; end
R = Struct.new(:a, :b) do
  def initialize(*x)
    super
  end
end
Z = Struct.new(:a, :b) do
  def initialize(a, b)
    super()
  end
end
F = Struct.new(:a, :b) do
  def initialize(a)
    super(a)
  end
end
M = Struct.new(:a) do
  def initialize(a)
    super(a, a)
  end
end
ZS = Struct.new(:a, :b) do
  def initialize(a, b = 7)
    b += 1
    super
  end
end
N = Struct.new(:a) do
  def initialize(a)
    @r = super
  end
  def r = @r
end
module Mod; def initialize(*a); super; @m = a.size; end; def m = @m; end
I = Struct.new(:a, :b) do
  include Mod
end
class J < Struct.new(:a, :b); include Mod; def initialize(a); super(a, a); end; end
e = begin; M.new(1); rescue ArgumentError => x; x.message; end
e2 = begin; R.new(1, 2, 3); rescue ArgumentError => x; x.message; end
[P.new(3).a, Q.new(3).a, Q2.new(1, 2).a, R.new(1, 2).to_a, R.new(1).to_a, R.new.to_a, Z.new(1, 2).to_a, F.new(5).to_a, e, e2, ZS.new(1).to_a, ZS.new(1, 2).to_a, N.new(4).r, N.new(4).a, P.new(3) == P.new(3), P.new(3).inspect, I.new(1, 2).to_a, I.new(1).m, J.new(5).to_a, J.new(5).m]
