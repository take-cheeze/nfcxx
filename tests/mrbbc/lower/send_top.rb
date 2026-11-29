def top(x) = x + 100
class A
  def f = 2
end
a = A.new
n = :top
[a.send(:top, 1), a.__send__(n, 2), 3.send(:top, 3), A.send(:top, 4), a.send(:f)]
