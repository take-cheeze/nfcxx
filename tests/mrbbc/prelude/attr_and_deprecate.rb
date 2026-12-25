class Dep
  def deprecate_constant(a, b:) = [a, b]
  def attr(x) = x
end
module Mu
  OLD = 1
  deprecate_constant :OLD
  attr :bound
end
class C
  include Mu
  def initialize = @bound = 8
end
p C.new.bound, Dep.new.attr(3), Dep.new.deprecate_constant(1, b: 2), Mu::OLD
module Kernel
  def checked? = true
end
module Outer
  Loc = Data.define(:count, :name)
end
class DataUser
  def define(x) = x
end
p Outer::Loc.new(count: 1, name: "a"), DataUser.new.define(4)
r = [3, 4, 5].each_slice(1).to_a.lazy.map { |x| x[0] > 3 ? [x[0]].lazy.find { |y| y == 4 } : nil }.reject(&:nil?).first
p r
