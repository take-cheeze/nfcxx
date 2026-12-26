# PACKED_DIRECT: a member read and written in place (no method of the names but the Structs'): every type at the ends of its
# range and outside it, two packed classes and a plain Struct that share names at different offsets, a subclass, a frozen
# instance, a site that makes its class again each time it runs, and classes that are collected.
W = Struct.packed(a: :u8, b: :i8, c: :u16, d: :i16, e: :u32, f: :i32, g: :u64, h: :i64, x: :f32, y: :f64)
Z = Struct.packed(h: :i8, y: :f64, a: :i64)
S = Struct.new(:a, :h, :y)
class Sub < W
end
def try
  yield
rescue => e
  "#{e.class}: #{e.message}"
end
def get(o) = [o.a, o.h, o.y]
def put(o, v, f)
  o.a = v
  o.h = v
  o.y = f
  o
end
out = []
w = W.new
[0, 1, 127, 128, 255, 256, -1, -128, -129].each { |v| out << [v, try { w.a = v; w.a }, try { w.b = v; w.b }] }
[32767, 32768, 65535, 65536, -32768, -32769].each { |v| out << [v, try { w.c = v; w.c }, try { w.d = v; w.d }] }
[2**31 - 1, 2**31, 2**32 - 1, 2**32, -2**31, -2**31 - 1].each { |v| out << [v, try { w.e = v; w.e }, try { w.f = v; w.f }] }
[2**62 - 1, 2**62, 2**63 - 1, 2**63, 2**64 - 1, 2**64, -1, -2**62, -2**62 - 1, -2**63, -2**63 - 1].each do |v|
  out << [v, try { w.g = v; w.g }, try { w.h = v; w.h }]
end
[1.5, 3, 0.1, -0.0, nil, "s"].each { |v| out << [v, try { w.x = v; w.x }, try { w.y = v; w.y }] }
[nil, 1.0, :s, "s"].each { |v| out << [try { w.a = v }, try { w.g = v }, w.a, w.g] }
objs = [W.new, Z.new, S.new, Sub.new, Z.new.freeze, W.new.dup]
3.times { |i| objs.each { |o| out << try { get(put(o, i + 1, i + 0.5)) } } }
def make(i) = Struct.packed(p: :u32, q: :f64).new(i, i * 0.5)
many = (0...40).map { |i| make(i) }
out << many.map { |o| o.p += 1; o.p + o.q }.sum
many = nil
made = 0
200.times { |i| o = make(i); made += o.p; GC.start if i % 50 == 0 }
out << made
s = 0.0
50.times { |i| w.y = i * 0.25; s += w.y * 2.0 + w.y }
out << s << (w.a = 7) << w.a << [w.b, w.c, w.d, w.e, w.f, w.g, w.h, w.x, w.y]
out
