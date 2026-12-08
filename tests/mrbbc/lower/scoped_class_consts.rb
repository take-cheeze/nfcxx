# `class A::B` at the top level: the body's cref is A::B alone, so its methods read A::B's constants and the top level's,
# not A's (K is :top in A::B though A::K exists); nested classes and `module A::N::M` (a GETMCNST chain) too.
K = :top
module A; K = :a; module N; end; end
class A::B
  def get; K; end
  def self.sget; K; end
end
class A::C
  K = 7
  def get; K; end
  class D; def get; K; end; end
end
module A::N::M
  Z = 3
  def self.z; [Z, K]; end
end
class A::E < StandardError
  def get; K; end
end
puts A::B.sget
puts A::B.new.get
puts A::C.new.get
puts A::C::D.new.get
puts A::N::M.z.inspect
puts A::E.new.get
class P; L = 2; def g; L; end; end
puts P.new.g
