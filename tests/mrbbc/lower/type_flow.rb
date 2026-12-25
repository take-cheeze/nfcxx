# TYPE_FLOW: the kinds of instance variables, parameters and results over the whole program; each part breaks one of them
class Pt
  attr_reader :x
  attr_accessor :peer, :late
  def initialize(x)
    @x = x
  end
  def who = "Pt"
  def twice = @x * 2
end
class Pt3 < Pt
  def who = "Pt3"
end
class Other
  attr_reader :x
  def initialize(x) = @x = "o#{x}"
  def who = "Other"
  def twice = "#{@x}#{@x}"
end

# proven: one class only
class Holder
  attr_reader :pt
  def initialize(pt)
    @pt = pt
  end
  def go = [@pt.x, @pt.who, @pt.twice, pt.x]
end
OUT = []
OUT << Holder.new(Pt.new(1)).go

# a subclass reaches the same parameter
class Holder2
  def initialize(pt) = @pt = pt
  def go = [@pt.x, @pt.who]
end
OUT << Holder2.new(Pt.new(2)).go << Holder2.new(Pt3.new(3)).go

# two classes that have nothing in common
class Holder3
  def initialize(pt) = @pt = pt
  def go = [@pt.x, @pt.who, @pt.twice]
end
OUT << Holder3.new(Pt.new(4)).go << Holder3.new(Other.new(5)).go

# never set before a read, and nil given later
class Lazy
  def initialize = nil
  def set = @p = Pt.new(6)
  def go = @p ? @p.x : :none
  def raw = @p.x
end
l = Lazy.new
OUT << l.go
begin
  l.raw
rescue NoMethodError => e
  OUT << :nomethod
end
l.set
OUT << l.go << l.raw

# an attr_writer from outside, with another class
q = Pt.new(7)
q.peer = Pt.new(8)
OUT << q.peer.who
q.peer = Other.new(9)
OUT << q.peer.who << q.peer.twice

# initialize reads the variable through self before it is set
class Early
  def initialize(p)
    OUT << show
    @p = p
  end
  def show = @p.nil?
end
OUT << Early.new(Pt.new(1)).show

# a subclass's method stores another class in its parent's variable
class Base
  def initialize = @v = Pt.new(10)
  def go = @v.who
end
class Sub < Base
  def swap = @v = Other.new(11)
end
s = Sub.new
OUT << Base.new.go << s.go
s.swap
OUT << s.go
OUT
