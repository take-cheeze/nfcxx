# `class Integer < Numeric` and `class Float < Numeric` reopen the core classes (bigdecimal/util.rb): the superclass is restated
class Integer < Numeric
  def twice = self * 2
end
class Float < Numeric
  def twice = self * 2
end
[3.twice, 1.5.twice, [Rational(1, 2)].inspect]
