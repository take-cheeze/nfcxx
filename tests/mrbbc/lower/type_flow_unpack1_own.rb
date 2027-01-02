# TYPE_FLOW, UNPACK1_KINDS: a program with an unpack1 of its own, and one whose method_missing answers it: no kind is assumed
class Odd
  def unpack1(f) = "odd #{f}"
end
class Box
  def initialize(o) = @v = o.unpack1('s<')
  def go = @v.to_s + "."
end
[Box.new(Odd.new).go, Box.new("ab").go]
