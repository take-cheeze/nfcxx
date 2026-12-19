# Array#sort, min and max of objects whose class defines <=> (Date, BigDecimal ... as native classes do)
class V
  attr_reader :n
  def initialize(n) = @n = n
  def <=>(o) = n <=> o.n
end
a = [V.new(3), V.new(1), V.new(2)]
bad = begin
  [V.new(1), 5].sort
  :no_error
rescue NoMethodError, ArgumentError
  :error
end
[a.sort.map(&:n), a.min.n, a.max.n, bad]
