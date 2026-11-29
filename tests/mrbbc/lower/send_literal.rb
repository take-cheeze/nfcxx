class A
  def hi(x) = x * 2
  def pair(a, b) = [a, b]
end
a = A.new
[a.send(:hi, 4), a.__send__("hi", 5), a.public_send(:hi, 6), a.send(:pair, 1, 2), a.public_send("pair", 3, 4)]
