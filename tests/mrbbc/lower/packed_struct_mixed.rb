# PACKED_STRUCT with what could break it: one call site whose receivers are packed instances, a plain Struct's and an
# attr_accessor object's in turn (the site's inline caches see them all), a member reader the class redefines, a writer
# reached by a computed name, instance variable reflection (a member is no instance variable), a subclass's own variables,
# and a program's own `packed`, `to_bytes` and `from_bytes`, which stay the program's.
P = Struct.packed(name: :u32, w: :f64)
Q = Struct.packed(name: :i8)
S = Struct.new(:name, :w)
class A
  attr_accessor :name, :w
  def initialize(n, w) = (@name = n; @w = w)
end
class Loud < P
  def name = super * 10
  def note=(v)
    @note = v
  end
  def note = @note
end
class Own
  def packed(**k) = k.keys
  def to_bytes = :mine
  def self.from_bytes(s, o = 0) = [s, o]
end
def bump(x)
  x.name += 1
  x.w = x.w + 0.5
  [x.name, x.w]
end
objs = [P.new(1, 1.0), S.new(2, 2.0), A.new(3, 3.0), Loud.new(4, 4.0), P.new(5, 5.0), A.new(6, 6.0)]
seen = []
3.times { objs.each { |o| seen << bump(o) } }
q = Q.new(-1)
names = [q, objs[0], objs[1], objs[2]].map { |o| o.name }
l = objs[3]
l.note = :n
l.public_send(:"w=", 9)
ivs = [l.instance_variables, l.instance_variable_get(:@name), l.instance_variable_get(:@note), objs[0].instance_variables]
[seen.last(6), names, l.to_a, l.note, l.w, ivs, Own.new.packed(a: :u32), Own.new.to_bytes, Own.from_bytes("s"), l.to_bytes.bytesize,
 Loud.from_bytes(l.to_bytes).name, P.new(1, 2) == P.new(1, 2.0), P.new(1, 2).eql?(P.new(1, 2)), P.new(1, 2).hash == P.new(1, 2).hash]
