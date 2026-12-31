# A method's return kind is the kind of every send of its name only when no builtin answers the name for a receiver
# that has no method of the program's: Own.from_bytes gives an Array, and a Struct.packed class's from_bytes (the
# builtin) an instance, whose `name` is the class's reader and not an Array's.
P = Struct.packed(name: :u32, w: :f64)
class Loud < P
  def name = super * 10
end
class Own
  def self.from_bytes(s, o = 0) = [s, o]
  def to_bytes = :mine
end
l = Loud.new(4, 4.0)
[Loud.from_bytes(l.to_bytes).name, P.from_bytes(l.to_bytes).name, Own.from_bytes("s"), Own.from_bytes("s").size,
 Own.new.to_bytes, l.to_bytes.bytesize]
