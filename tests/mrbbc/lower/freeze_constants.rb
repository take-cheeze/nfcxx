# Object.__freeze_constants (the closed world's rule for a booted program): before it, constants are set, reassigned and removed as
# ever; after it each of those, a new class or module included, raises FrozenError and changes nothing. Reading, reopening a class
# and classes with no constant still work.
module Cfg
  LIMIT = 1
  GONE = 2
end
Cfg.const_set(:LIMIT, 3)
Cfg.send(:remove_const, :GONE)
Cfg::MODE = "boot"
LATER = 4

def try
  yield
  "allowed"
rescue FrozenError => e
  e.message
end

Object.__freeze_constants
Object.__freeze_constants

a = try { Cfg.const_set(:LIMIT, 9) }
b = try { Cfg::MODE = "request" }
c = try { Cfg.const_set(:FRESH, 1) }
d = try { Cfg.send(:remove_const, :MODE) }
e = try { Cfg::MODE }
f = try { module Cfg; class Late; end; end }
g = try { module Cfg; def self.more = LIMIT + LATER; end }
h = try { Class.new { def x = 1 }.new.x }
i = try { module Cfg; private_constant :LIMIT; end }
# the runtime's own lazy set-up (a built-in made at its first use) is no constant of the program's
j = try { ["a".encoding.name, Rational(1, 2).to_s, (1..2).each_slice(2).to_a, Struct.new(:a).new(7).a] }
[a, b, c, d, e, f, g, h, i, Cfg::LIMIT, Cfg::MODE, Cfg.more, Cfg.const_defined?(:FRESH), Cfg.const_defined?(:Late), j]
