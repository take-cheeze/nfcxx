# TYPE_FLOW, ALIAS_BY_NAME: an alias of send is a call by a computed name under a name the flow does not read, so the program
# has no type flow: H#scale's parameter is an Integer at every send the program spells, and a Float through the alias.
class H
  alias snd send
  alias_method :psnd, :public_send
  def initialize = @k = 2
  def scale(v) = v * @k
  def set(v) = @k = v
  def via(n, v) = snd(n, v)
  def pub(n, v) = psnd(n, v)
end
h = H.new
a = h.scale(3)
b = h.via(:scale, 1.5)
h.pub(:set, 0.5)
out = [a, b, h.scale(3), h.via(:scale, 4)]
p out
