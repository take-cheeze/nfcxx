# Class#inherited: a class body's, Class.new's and a module's hook, before the body runs.
r = []
r << begin
  $l0 = []; class A1; def self.inherited(k); $l0 << k; super; end; end; class A2 < A1; end; $l0.size
end
r << begin
  $l1 = []; class A3; def self.inherited(k); $l1 << k.name; end; end; class A4 < A3; end; $l1
end
r << begin
  $l2 = []; class A5; def self.inherited(k) = $l2 << 1; end; A6 = Class.new(A5); $l2
end
r << begin
  class A7; def self.inherited(k); (@s ||= []) << 1; end; def self.s = @s; end; class A8 < A7; X = 1; end; A7.s
end
r << begin
  class A9; def self.inherited(k); @s = 1; super; end; def self.s = @s; end; class B8 < A9; X = 1; end; A9.s
end
r << begin
  class B1; def self.inherited(k); @s = k; end; class << self; attr_reader :s; end; end; class B2 < B1; end; B1.s
end
r << begin
  class I1; def self.inherited(k); super; (@s ||= []) << k.name; end; def self.s = @s; end; class I2 < I1; end; class I3 < I2; end; Class.new(I1); [I1.s, I2.s]
end
r << begin
  class J1; def self.inherited(k); k.setup; end; def self.setup; @a = 5; end; def self.a = @a; end; class J2 < J1; B = a; end; K = Class.new(J1) { @b = a }; [J2::B, K.a, J1.a]
end
r << begin
  module HM; def inherited(k); super; (@@x ||= []) << k; end; def self.x = @@x; end; class L1; extend HM; end; class L2 < L1; end; HM.x
end
r << begin
  class M1x; class << self; def inherited(k); raise "no #{k}"; end; end; end; begin; class M2x < M1x; end; rescue => e; e.message; end
end
r
