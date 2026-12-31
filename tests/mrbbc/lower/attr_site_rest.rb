# ATTR_SITE: a site whose receivers keep being refused for their shape rests (no learning call for 1024 lookups) and
# tries again. One reader site sees, in turn: objects with a singleton method (the singleton's answer must win, far past
# the 64 refusals and the rest), plain objects (the slot), an object with a variable set outside initialize by
# instance_variable_set (no slot), and an extended object.
class Pt
  attr_reader :x, :late
  def initialize(x) = @x = x
end
module Twice
  def x = super * 2
end
def rd(o) = o.x
def lt(o) = o.late
odd = Pt.new(5)
def odd.x = -1
plain = Pt.new(7)
ext = Pt.new(9)
ext.extend(Twice)
sum = 0
3000.times { sum += rd(odd) }
3000.times { sum += rd(plain) }
3000.times { |i| sum += rd(i.odd? ? odd : plain) }
2000.times { sum += rd(ext) }
spill = Pt.new(1)
spill.instance_variable_set(:@late, 4)
late = 0
1500.times { late += lt(spill) }
1500.times { late += lt(plain).to_i }
[sum, late, rd(odd), rd(plain), rd(ext), lt(spill), lt(plain)]
