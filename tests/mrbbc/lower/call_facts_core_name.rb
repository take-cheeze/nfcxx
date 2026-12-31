# CALL_FACTS (mrb_lower_plans.hpp's call_facts_prepare): after `x.m` returns, x is an instance of the one class that defines
# m, unless a core class answers m too. The runtime has core methods that mruby lacks (Array#sum, Array#tally): after
# `d.sum` of an Array d the next `d.sum` is still the Array's, not a direct call of Box#sum with an Array for self.
class Box
  def initialize
    @h = {1 => 2}
  end

  def sum
    @h.values.sum
  end

  def tally
    @h.size
  end

  def only_here
    7
  end
end

def run(d)
  a = d.sum
  b = d.sum
  c = d.tally
  e = d.tally
  [a, b, c, e]
end

d = [1, 2, 2]
b = Box.new
r = [d.sum, d.sum, b.sum, b.sum, run(d), run(b), run(1..3)]
# the static path: a name only Box answers
x = b
r << x.only_here << x.only_here
r << (begin; d.only_here; d.only_here; rescue NoMethodError => e; e.class; end)
r
