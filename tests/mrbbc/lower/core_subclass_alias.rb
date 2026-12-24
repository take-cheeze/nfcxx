# [] of a subclass of Array that no class statement names (Class.new(Array)), or that an alias defines: the inline index of an
# Array leaves both to the class's method.
class Ring < Array
  def wrap(i) = "wrap #{i}"
  alias [] wrap
end
Anon = Class.new(Array) do
  def [](i) = "anon #{i}"
  def []=(i, v)
    push(v + i)
  end
end
def at(x, i) = x[i]
def put(x, i, v)
  x[i] = v
  x
end
ring = Ring.new
ring.push(1)
anon = Anon.new
anon.push(1)
[at(ring, 0), at(anon, 0), put(anon, 0, 5).size, put(ring, 0, 5).last, at([7, 8], 1), at(put([1], 0, 2), 0)]
