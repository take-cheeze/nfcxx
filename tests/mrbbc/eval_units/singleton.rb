# instance_eval of a class (its singleton: class methods) and of a module
class Reg
  instance_eval "def make(n) = new.tap { |r| r.name = n }"
  attr_accessor :name
end
module Util
  instance_eval "def twice(x) = x * 2"
end
puts Reg.make("a").name, Util.twice(21)
