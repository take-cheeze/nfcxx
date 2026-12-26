# PARAM_FACTS: with names made at run time, a method may be called by any of them.
class A
  attr_accessor :x
  def initialize = @x = [1]
  def one(a) = a.is_a?(A)
end
a = A.new
p a.one(A.new)
%w[o a].each { |s| p a.send((s + "ne").to_sym, 1) if s == "o" }
a.x = [2]
p a.x.nil?
a.send("#{"x"}=", nil)
a.x.nil?
