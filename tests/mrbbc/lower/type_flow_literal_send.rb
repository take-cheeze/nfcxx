# TYPE_FLOW, LITERAL_SEND: a send of a literal name is the call of that name, on any receiver and of a private method
# too, and does not turn the flow off. H#scale's parameter is an Integer at every call the program spells and a Float or a
# String through the literal sends, so it has no kind; H#twice, which no send names, keeps its Integer.
class H
  def initialize = @k = 2
  def scale(v) = v * @k
  def twice(v) = v + v
  def via(v) = send(:scale, v)
  def pub(o, v) = o.public_send(:scale, v)
  def blk(v) = __send__(:each_k, v) { |x| x + 1 }
  def each_k(v) = yield(v) * @k
  def hid(v) = send(:secret, v)

  private

  def secret(v) = [v, @k]
end
h = H.new
out = [h.scale(3), h.twice(4), h.via(1.5), h.pub(H.new, "ab"), h.blk(5), h.hid(:s), h.send(:secret, 1), h.scale(7)]
p out
