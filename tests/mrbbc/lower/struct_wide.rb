# Struct.new of more than fourteen literal members: the names reach new in an Array (ARRAY, then a send of n = 15), and
# the readers and writers are static as a shorter Struct's are (struct_names). A splat of a literal Array is the same
# code; an Array the program computes is not (the run-time accessors), and neither is one whose member is no Symbol.
W = Struct.new(:a1, :a2, :a3, :a4, :a5, :a6, :a7, :a8, :a9, :a10, :a11, :a12, :a13, :a14, :a15, :a16,
               :b1, :b2, :b3)
L = Struct.new(*[:p, :q])
names = [:u, :v]
names << :w
C = Struct.new(*names)
w = W.new(1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19)
w.b3 = w.a1 + w.b2
l = L.new(1, 2)
c = C.new(3, 4, 5)
c.w = c.u + c.v
r = [w.a16, w.b3, w.to_a.size, W.members.size, W.members.last, w == w.dup, l.p + l.q, L.members, c.w, C.members]
class W
  def a1
    :reopened
  end
end
r << w.a1 << w.a2
r
