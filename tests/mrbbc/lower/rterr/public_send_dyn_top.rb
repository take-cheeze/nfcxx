def top(x) = x + 100
class A; end
n = :top
A.new.public_send(n, 1)
