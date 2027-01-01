# CONST_NARROW: a const_set or remove_const of a name no literal gives may change any constant, so the program has no closed
# constants.
module Cfg
  A = 1
  B = 2
  def self.a = A
  def self.b = B
end
def change(mod, name, value)
  mod.__send__(:remove_const, name)
  mod.const_set(name, value)
end
r = [Cfg.a, Cfg.b]
[:A, "B"].each_with_index { |n, i| change(Cfg, n, 10 + i) }
r + [Cfg.a, Cfg.b, Cfg::A, Cfg::B]
