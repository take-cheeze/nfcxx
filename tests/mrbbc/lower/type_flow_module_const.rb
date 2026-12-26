# TYPE_FLOW: a value constant read through its module (Codes::ADD) has the kind a bare read of the name has
module Codes
  ADD = 1
  SUB = 2
  NAME = "codes"
  LIST = [1, 2]
end
module Other
  MIXED = 1
end
class Deep
  MIXED = "one"
  module Inner
    LIMIT = 10
  end
end
class Run
  def step(code, a, b)
    case code
    when Codes::ADD then a + b
    when Codes::SUB then a - b
    else Codes::NAME + code.to_s
    end
  end
  def sizes = [Codes::NAME.size, Codes::LIST.size, Deep::Inner::LIMIT + 1]
  def mixed = [Other::MIXED + 1, Deep::MIXED + "!"]
  def core = [Float::INFINITY > 1, Codes::ADD === 1, Codes::ADD === 1.0, Codes::ADD === "1"]
end
r = Run.new
[r.step(1, 5, 3), r.step(2, 5, 3), r.step(3, 5, 3), r.sizes, r.mixed, r.core]
