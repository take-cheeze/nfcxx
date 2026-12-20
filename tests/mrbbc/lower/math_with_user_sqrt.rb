# Math.sqrt and Math.log when the program defines methods of the same names (BigDecimal#sqrt in bigdecimal.rb): the builtin
# runs for the receiver Math
class Foo
  def sqrt(x) = x + 1
  def log(x) = x + 2
  def atan2(y, x) = y + x
end
[Foo.new.sqrt(1), Math.sqrt(4.0), Math.log(1.0), Foo.new.log(1), Foo.new.atan2(1, 2), Math.atan2(0.0, 1.0)]
