class Chain
  def prepend(*args) = [:chain_prepend, args]
  def run = prepend(1, 2)
end
module Loud
  def hi
    s = super
    "loud " + s
  end
end
class Greeter
  def hi = "hi"
  prepend Loud
end
class Greeter2
  def hi = "hi2"
end
module Loud2
  def hi
    s = super
    "loud2 " + s
  end
end
Greeter2.prepend(Loud2)
[Chain.new.run, Greeter.new.hi, Greeter2.new.hi, Greeter.ancestors.first(2) == [Loud, Greeter]]
