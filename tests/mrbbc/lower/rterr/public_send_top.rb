def top(x) = x + 100
class A; end
A.new.public_send(:top, 1)
