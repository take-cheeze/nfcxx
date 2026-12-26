# PACKED_STRUCT: Struct.packed(member: :type, ...) is a Struct class whose instances keep the members as bytes of the types,
# laid out as a C struct; everything a Struct does works on them. Members start at 0, an Integer member takes an Integer of
# its range, a Float member a Float or an Integer.
Sym = Struct.packed(name: :u32, info: :u8, other: :i8, shndx: :u16, value: :u64, size: :i64)
Vec = Struct.packed(x: :f64, y: :f32, n: :i16, m: :i32)
class Tagged < Sym
  def initialize(*a)
    super
    @tag = :t
  end
  def tag = @tag
  def big? = value > 0xffff_ffff
end
s = Sym.new(1, 2, -3, 4, 5, -6)
z = Sym.new
t = Tagged.new(7, 255, -128, 65535, 2**64 - 1, -(2**63))
v = Vec.new(1.5, 0.1, -32768, 2**31 - 1)
v.x += 1
v.n = 7
s.value = 2**40
s[:info] = 9
s[0] += 1
d = s.dup
d.name = 100
f = Sym.new(1).freeze
errors = [-> { s.info = 256 }, -> { s.other = -129 }, -> { s.value = -1 }, -> { s.value = 2**64 }, -> { s.size = 2**63 },
          -> { s.name = 1.5 }, -> { s.name = nil }, -> { v.x = "1" }, -> { f.name = 2 }, -> { Sym.new(1, 2, 3, 4, 5, 6, 7) },
          -> { Sym.from_bytes("short") }, -> { Sym.from_bytes(s.to_bytes, 1) }, -> { f.name = nil }, -> { Sym.new(nope: 1) },
          -> { s[9] = 1 }, -> { s[:nope] = 1 }].map do |e|
  e.call
  :none
rescue => err
  [err.class, err.message]
end
a, b = *z
[s.to_a, z.to_a, t.to_a, t.tag, t.big?, v.to_a, v.x.class, v.n.class, d.name, s.name, s == d, s == s.dup, Sym.members,
 s.to_h == {name: 2, info: 9, other: -3, shndx: 4, value: 2**40, size: -6}, s.inspect, [a, b], Sym.new(1, 2) == Sym.new(1, 2),
 t.is_a?(Struct), s.each.to_a.size, f.frozen?, s.instance_variables, t.instance_variables, Sym.new(info: 3, size: 4).to_a,
 Sym.bytesize, Vec.bytesize, s.to_bytes, Sym.from_bytes(s.to_bytes) == s, Vec.from_bytes("pad" + v.to_bytes, 3).to_a,
 Tagged.from_bytes(t.to_bytes).tag, Tagged.bytesize, "abc".bytesize, errors]
