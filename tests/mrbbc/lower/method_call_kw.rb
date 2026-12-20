# Method#call, .(), [] and to_proc with keyword arguments; UnboundMethod#bind(...).call and bind_call
class C
  def m(a, k: 1, j: 2) = [a, k, j]
  def r(a, **o) = [a, o.keys]
  def n(a, b = 0, k:) = [a, b, k]
end
class D < C
  def m(a, k: 3, j: 4) = [:d, super]
end
c = C.new
m = c.method(:m)
[m.call(1, k: 5), m.(2, j: 7), m[3, k: 8], m.to_proc.call(4, k: 9), m.to_proc.(5), c.method(:r).call(1, z: 2),
 c.method(:n).call(1, k: 2), C.instance_method(:m).bind(D.new).call(6, j: 1),
 C.instance_method(:m).bind_call(c, 7, k: 0), D.new.method(:m).call(8, k: 9)]
