# TYPE_FLOW: every way to an initialize: a class of the same name in a module, new in a class's own methods, super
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
class V2
  def initialize(v) = @v = v
  def go = [@v.tag, @v.only]
end
class V3
  def initialize(v) = @v = v
  def go = [@v.tag, @v.only]
  def self.make(v) = new(v)
  class << self
    def make2(v) = new(v)
  end
end
class V3s < V3
end
class V4
  def initialize(v) = @v = v
  def go = [@v.tag, @v.only]
end
class V4s < V4
  def initialize(v)
    super
    @w = v
  end
end
class V5
  def initialize(v) = @v = v
  def go = [@v.tag, @v.only]
end
class V5s < V5
  def initialize(v) = super(v)
end
module In
  class V6
    def initialize(v) = @v = v
    def go = [@v.tag, @v.only]
  end
end
class V6
  def initialize(v) = @v = v
  def go = [@v.tag, @v.only]
end
class V7
  attr_reader :v
  def initialize(v) = @v = v
  def go = [v.tag, v.only]
end
class V7
  def turn(o) = @v = o
end
class V8
  def initialize(v)
    @v = v
    [1].each { @v = B.new }
  end
  def go = [@v.tag, @v.only]
end
class V9
  def initialize(v)
    put(v)
  end
  def put(v)
    u = v
    [1].each { u = B.new } if v.only == 1
    @v = u
  end
  def go = [@v.tag, @v.only]
end
class V10
  def initialize(v)
    @v = v
    yield self
  end
  def swap = @v = B.new
  def go = [@v.tag, @v.only]
end
out = []
out << V1.new(A.new).go
out << V2.new(A.new).go
out << V3.new(A.new).go << V3s.make(B.new).go << V3.make2(A.new).go << V3s.make2(B.new).go
out << V4.new(A.new).go << V4s.new(B.new).go
out << V5.new(A.new).go << V5s.new(B.new).go
out << V6.new(A.new).go << In::V6.new(B.new).go
s = V7.new(A.new)
out << s.go
s.turn(B.new)
out << s.go
out << V8.new(A.new).go << V9.new(A.new).go
out << V10.new(A.new) { |x| x.swap }.go << V10.new(A.new) { nil }.go
out
