# TYPE_FLOW: new on a class that no constant names
class A
  def tag = "A"
  def only = 1
end
class B
  def tag = "B"
  def only = "one"
end
class V1
  def initialize(v) = @v = v
  def go = [@v.tag, @v.only]
end
class V6 < V1
end
class V2
  def initialize(v) = @v = v
  def go = [@v.tag, @v.only]
end
Alias = V2
def pick(i) = [V1, V6, V2][i]
out = []
out << V1.new(A.new).go << V2.new(A.new).go
[V1].each { |k| out << k.new(B.new).go }
out << (out.size == 3 ? V6 : V1).new(B.new).go
out << Alias.new(B.new).go
out << pick(2).new(B.new).go
out
