# TYPE_FLOW, METHOD_COMPUTED: `method(name)` of a computed name leaves type flow on. The methods the name may select take
# anything (H#scale's parameter is an Integer at every send the program spells, a Float through the Method), a method
# of another count of parameters called by the Method too, and an Array the Method's receiver is stores what its callers give.
class H
  def initialize = @k = 2
  def scale(v) = v * @k
  def both(a, b) = a + b
  def pick(n) = method(n)
end
class Other
  def scale(v) = v + 1
end
h = H.new
a = h.scale(3)
m = h.pick(("sc" + "ale").to_sym)
b = m.call(1.5)
c = h.pick(:both).call(0.5, 1)
list = [1, 2]
name = ("pu" + "sh").to_sym
list.method(name).call(2.5)
t = 0
list.each { |e| t += e }
out = [a, b, c, t, Other.new.scale(1), h.pick(:scale).call(4)]
p out
