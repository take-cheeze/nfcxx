# PACKED_STRUCT arrays and views: Klass.array(n) and Klass.array_from(string, offset, count) keep their records in one buffer
# whose elements are views (instances whose members are the buffer's bytes), and Klass.view(string, offset) is a frozen
# instance over the bytes of a frozen String. A view is an instance in every other way, and a dup of one is on its own.
Sym = Struct.packed(name: :u32, info: :u8, value: :u64, w: :f64)
class Fat < Struct.packed(a: :u16, b: :i8)
  def sum = a + b
  attr_accessor :note
end
def err
  yield
rescue => e
  [e.class, e.message]
end
out = []
arr = Sym.array(4)
out << [arr.size, arr.length, arr[0], arr[4], arr[-5], arr.to_bytes.bytesize]
v = arr[1]
v.name = 7
v.value = 2**63 + 5
v[:w] = 1.5
arr[1].info += 9
out << [arr[1], v, arr[-3] == v, v.eql?(arr[1]), v.hash == arr[1].hash, v.to_a, v.to_h == {name: 7, info: 9, value: 2**63 + 5, w: 1.5}, v.class]
d = v.dup
d.name = 100
c = v.clone
c.name = 200
out << [v.name, d.name, c.name, d.frozen?, d.to_bytes == v.to_bytes, d.value == v.value]
# an assignment copies the bytes in: an instance taken before sees them
arr[1] = Sym.new(1, 2, 3, 4)
out << [v, v.w]
arr[2] = v
v.name = 50
arr[3] = arr[2]
out << [arr[2].name, arr[3], arr[1].name]
r = arr.each { |x| x.info = x.name % 200 }
out << [r.equal?(arr), arr.to_a.map(&:info)]
seen = []
arr.each_with_index { |x, i| seen << [x.name, i]; x.w = i / 2.0 }
out << [seen, arr.to_a.map(&:w), [*arr].size]
out << [arr.each { |x| break x.name if x.name > 0 }, arr.each_with_index { |x, i| break i if x.name == 1 }]
first, *rest = *arr
out << [first, rest.size]
# the buffer outlives the array, and each view on its own keeps it
keep = Array.new(3) { |i| a = Fat.array(20); a[i].a = 40 + i; a[i].b = -i; a[i] }
junk = Array.new(200) { |i| "x" * i }
out << [keep, keep.map(&:sum), junk.size]
# a view has instance variables of its own class's methods, and none for the buffer
f = Fat.array(2)[1]
out << [f.instance_variables, f.note]
f.note = :hello
f.b = -3
out << [f.instance_variables, f.note, f.b, f.dup.note, f.instance_variable_get(:@a), f.remove_instance_variable(:@note), f.instance_variables, f]
# bytes in and out
bytes = "__" + Fat.new(1, 2).to_bytes + Fat.new(300, -4).to_bytes + "z"
fs = Fat.array_from(bytes, 2)
out << [fs.size, fs.to_a, fs.to_bytes == bytes.byteslice(2, 8), Fat.array_from(bytes, 6, 1)[0], Fat.array_from(bytes, 2, 0).to_a, Fat.array_from("").size]
fs[0].a = 9
out << [bytes.getbyte(2), fs[0].sum]
fs2 = fs.dup
fs2[0].a = 11
out << [fs[0].a, fs2[0].a, fs2.size]
# a frozen String's view
[bytes.dup.freeze, (bytes * 40).freeze, "\x01\x00\x02\x00".b.freeze].each do |s|
  off = s.bytesize < 5 ? 0 : 2
  w = Fat.view(s, off)
  part = s.byteslice(0, s.bytesize - 1)
  part << "more"
  out << [w, w.sum, w.frozen?, w.to_bytes == s.byteslice(off, 4), w == Fat.new(1, 2), part.bytesize - s.bytesize]
  e = err { w.a = 5 }
  out << [e[0], err { w[:a] = "x" }[0], err { w.note = 1 }[0]]
  y = w.dup
  y.a = 5
  out << [y.frozen?, y, w.a, w.clone.frozen?]
end
u = Fat.view("abcdefghij".freeze, 3)
out << [u.a == 0x6564, u.b]
# freeze
fs.freeze
out << [fs.frozen?, fs[1].frozen?, err { fs[0] = Fat.new(1, 1) }[0], err { fs[0].a = 1 }[0], fs.dup.frozen?, fs.dup[0].frozen?]
# errors
out << err { Fat.array(-1) } << err { Fat.array("3") } << err { Fat.array(nil) }
out << err { Fat.view("abcd".dup) } << err { Fat.view("abc".freeze) } << err { Fat.view("abcd".freeze, 1) } << err { Fat.view("abcd".freeze, -1) } << err { Fat.view(3) }
out << err { Fat.array_from("abcd", 5) } << err { Fat.array_from("abcd", 0, 2) } << err { Fat.array_from("abcd", 0, -1) } << err { Fat.array_from([1]) }
g = Fat.array(2)
out << err { g[2] = Fat.new } << err { g[-3] = Fat.new } << err { g[0] = Sym.new } << err { g[0] = nil } << err { g[0] = 1 } << err { g["0"] } << err { g[0].a = 70000 } << err { g[0].b = nil }
out << [g[0], g.respond_to?(:each), g.respond_to?(:pop), g.respond_to?(:size), g.is_a?(Array), g.class.name]
out << (g[0] in {a: 0, b: 0}) << (case g[1]; in [a, b] then a + b end)
out
