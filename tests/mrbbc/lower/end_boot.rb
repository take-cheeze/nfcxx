# Object.__end_boot (the closed world's rule for a booted program): while it boots, constants and methods are redefined and removed
# as ever; after the call each of those raises FrozenError and changes nothing. New constants, classes and methods still work, a
# program class's override of an inherited method and a change of visibility included.
module Cfg
  LIMIT = 1
  GONE = 2
end
class Box
  def size = 1
  def gone = 2
  def self.make = 3
end
Cfg.const_set(:LIMIT, 3)
Cfg.send(:remove_const, :GONE)
class Box
  def size = 10
  send(:remove_method, :gone)
end

def try
  yield
  "allowed"
rescue FrozenError => e
  e.message
end

Object.__end_boot
Object.__end_boot

a = try { Cfg.const_set(:LIMIT, 9) }
b = try { Cfg.send(:remove_const, :LIMIT) }
c = try { class Box; def size = 99; end }
d = try { class Box; def self.make = 99; end }
e = try { Box.send(:define_method, :size) { 99 } }
f = try { Box.send(:alias_method, :size, :class) }
g = try { Box.send(:remove_method, :size) }
h = try { Box.send(:undef_method, :size) }
i = try { class String; def upcase = "no"; end }
j = try { Cfg.const_set(:FRESH, 1); class Box; def fresh = 4; def to_s = "box"; end }
k = try { class Sub < Box; def size = 20; end }
l = try { class Box; private :fresh; end }
[a, b, c, d, e, f, g, h, i, j, k, l, Cfg::LIMIT, Box.new.size, Box.make, Box.new.to_s, Sub.new.size, "a".upcase]
