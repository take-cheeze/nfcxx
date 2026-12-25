# TYPE_FLOW: a module and a class of one last name in two scopes, and a class of a name the program assigns
class A
  def tag = "A"
end
class B
  def tag = "B"
end
module One
  class Data
    def initialize(v) = @v = v
    def go = @v.tag
  end
end
module Two
  module Data
    def self.go(v) = v.tag
  end
end
class Up
  def initialize(v) = @v = v
  def go = "up #{@v.tag}"
end
Made = Class.new(Up)
class Made
  def more = "#{go} #{@v.tag}"
end
class One::Late
  def initialize(v) = @v = v
  def go = "late #{@v.tag}"
end
class Late
  def initialize(v) = @v = v
  def go = "top #{@v.tag}"
end
out = [One::Data.new(A.new).go, Two::Data.go(B.new), Made.new(B.new).more, Up.new(A.new).go]
out << One::Late.new(A.new).go << Late.new(B.new).go
out
