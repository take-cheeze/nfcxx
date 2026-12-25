# `!` in place (the runtime's first answer for any receiver), and Math read as a constant of the core.
class Box
  attr_accessor :v
  def initialize(v) = @v = v
  def none = !@v
  def twice_not(x) = !!x
end

b = Box.new(nil)
p b.none, Box.new(false).none, Box.new(0).none, Box.new("").none, Box.new([]).none, Box.new(b).none
p b.twice_not(nil), b.twice_not(1.5), b.twice_not(:a), !b, !nil, !true, !(1 << 70)
def root(x) = Math.sqrt(x)
p root(16.0), Math.sqrt(4), Math::PI > 3, (Math.sqrt("x") rescue "raised")
!b.v
