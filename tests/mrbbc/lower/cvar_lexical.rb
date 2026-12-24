# A class variable belongs to the class or module the code is written in, whatever self is.
r = []
r << begin
  module Mv0; def inc; @@n ||= 0; @@n += 1; end; end; class Av0; include Mv0; end; class Bv0; include Mv0; end; [Av0.new.inc, Bv0.new.inc]
end
r << begin
  module Mv1; @@n = 5; def inc; @@n += 1; end; end; class Av1; include Mv1; end; class Bv1; include Mv1; end; [Av1.new.inc, Bv1.new.inc]
end
r << begin
  module Mv2; @@n = 5; def self.n; @@n; end; def inc; @@n += 1; end; end; class Av2; include Mv2; end; Av2.new.inc; [Mv2.n, Av2.class_variable_get(:@@n), Av2.class_variables, Av2.class_variable_defined?(:@@n)]
end
r << begin
  class Pv3; @@v = 1; def self.v; @@v; end; def set(x); @@v = x; end; end; class Qv3 < Pv3; def self.w; @@v; end; end; Qv3.new.set(4); [Pv3.v, Qv3.w, Qv3.v]
end
r << begin
  class Pv4; def self.v; @@v ||= name; end; end; class Qv4 < Pv4; end; [Qv4.v, Pv4.v]
end
r << begin
  class Pv5; def v; @@v ||= self.class.name; end; end; class Qv5 < Pv5; end; [Qv5.new.v, Pv5.new.v]
end
r << begin
  module Mv6; class C; def v; @@v ||= 0; @@v += 1; end; end; class D < C; end; end; [Mv6::D.new.v, Mv6::C.new.v]
end
r << begin
  class Pv7; class << self; def v; @@v ||= 3; end; end; def w; [1].map { @@v }; end; end; Pv7.v; Pv7.new.w
end
r << begin
  class Av8; @@list = []; def self.inherited(k); super; @@list << k.name; end; def self.list; @@list; end; end; class Bv8 < Av8; end; class C < Bv8; end; Av8.list
end
r << begin
  module CvN; @@k = 1; def self.r; [defined?(@@k), defined?(@@nope)]; end; end; CvN.r
end
r << begin
  class CvA; def r; @@none; end; end; class CvB < CvA; end; begin; CvB.new.r; rescue NameError => e; e.message; end
end
r
