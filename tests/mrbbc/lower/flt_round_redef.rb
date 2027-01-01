# FLT_ROUND against a program's own abs, ceil and floor: a method of the name anywhere in the program keeps every site the
# send.
class Meter
  def initialize(v) = @v = v
  def abs = [:abs, @v]
  def ceil = [:ceil, @v]
  def floor = [:floor, @v]
  def *(o) = self
  def -(o) = self
end
def mixed(x, y) = [(x * y).abs, (x * y).ceil, (x * y).floor]
out = []
out << [mixed(-1.5, 3.0), mixed(Meter.new(2.5), 1), mixed(2, 7)]
out
