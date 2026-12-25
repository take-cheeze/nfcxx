# Hash#value? and has_value?: by ==, true also under a nil key; a program's own value? on its class is still found.
class Box
  def value?(v) = "box #{v}"
end
class Same
  def initialize(n) = @n = n
  attr_reader :n
  def ==(other) = other.is_a?(Same) && other.n == n
end
h = { nil => "R", a: 1, b: Same.new(3) }
r = [h.value?("R"), h.value?(1.0), h.has_value?(Same.new(3)), h.value?(Same.new(4)), {}.value?(nil), Box.new.value?(2)]
h.delete(nil)
r << h.value?("R")
begin
  [1].value?(1)
rescue NoMethodError
  r << "no method"
end
r
