# private and protected of an attr_* call: its value is the Array of names
class A
  def initialize = (@a, @b, @c = 1, 2, 3)
  protected attr_reader :a
  private attr_accessor :b, :c
  def t(o) = [o.a, b, c]
end
p A.new.t(A.new)
%i[a b c=].each do |name|
  A.new.public_send(name, *(name == :c= ? [1] : []))
rescue NoMethodError
  p [:refused, name]
end
