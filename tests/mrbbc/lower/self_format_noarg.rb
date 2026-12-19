class A
  def format = :a
  def go = format
end
class B
  def go = format("%03d", 7)
end
[A.new.go, B.new.go]
