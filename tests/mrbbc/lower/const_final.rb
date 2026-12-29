# A closed-world program's constants are final (mrbbc_consts_final; --no-const-final leaves it out): one that is set is not
# reassigned or removed, and the attempt changes nothing. New constants, classes and modules, and reopening one, are as ever.
module Cfg
  LIMIT = 1
  class Kept; end
end

def try
  yield
  "allowed"
rescue FrozenError => e
  e.message
end

a = try { Cfg.const_set(:LIMIT, 9) }
b = try { Cfg::LIMIT = 9 }
c = try { Cfg.send(:remove_const, :LIMIT) }
d = try { Cfg.send(:remove_const, :Kept) }
e = try { Cfg.const_set(:Kept, 2) }
f = try { String = 1 }
g = try { Cfg.const_set(:FRESH, 1); Cfg::MODE = "request"; module Cfg; class Late; end; end }
h = try { class Cfg::Kept; def x = 1; end }
i = try { LATER = [Struct.new(:a).new(7).a, (1..2).each_slice(2).to_a, Rational(1, 2).to_s] }
[a, b, c, d, e, f, g, h, i, Cfg::LIMIT, Cfg::Kept.new.x, Cfg::FRESH, LATER]
