# A class nested in a module shadows a top-level constant of the same name inside the module (the lexical lookup).
class Pair
  def initialize(a) = @a = a
  def a = @a
end
Fn = Pair
module Qbe
  class Fn
    def initialize(x) = @x = x
    def emit = "qbe #{@x}"
  end
  def self.go = Fn.new(3).emit
  def self.top = ::Fn.new(4).a
end
[Qbe.go, Fn.new(1).a, Qbe::Fn.new(2).emit, Qbe.top]
