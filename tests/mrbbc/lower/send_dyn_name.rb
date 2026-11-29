class A
  def one = 1
  def add(x) = x + 10
end
a = A.new
m = :add
k = "one"
[a.send(m, 5), a.send(k), a.public_send(m, 1), 5.send(:to_s), a.send(:one)]
