# A method that takes literal arrays as values from self calls (vargs) is still called with arrays through send and
# public_send, with a receiver, and from a block; a method_missing gets them as arrays too.
def dist(p, q)
  dx = p[0] - q[0]
  dy = p[1] - q[1]
  dx * dx + dy * dy
end
def at(a, i) = a[i]
class Box
  def dist(p, q) = p[0] * q[1]
  def call_self = dist([2, 3], [4, 5])
  def method_missing(name, *args) = [name, args]
  def call_missing = nothing([1, 2], [3])
end
def run(b)
  r = [
    send(:dist, [1, 2], [4, 6]), b.public_send(:dist, [0, 1], [3, 4]), send(:at, [5, 6, 7], -1),
    b.dist([2, 3], [4, 5]), b.send(:dist, [2, 3], [4, 5]), b.call_self, b.call_missing,
    [1, 2].map { |i| dist([i, i], [0, 0]) }, dist([1, 2], [1, 2]), at([1, 2, 3], 1)
  ]
  t = 0
  i = 0
  while i < 200
    t += send(:dist, [i, 0], [0, 1]) + dist([i, 0], [0, 1]) + at([i, 1, 2], i % 3)
    i += 1
  end
  [r, t]
end
run(Box.new)
