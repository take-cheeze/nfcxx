# PACKED_ATOMIC: atomic_get, atomic_set, fetch_add and compare_and_set of a packed instance's Integer members, and the arrays
# of Klass.shared (one process here; tests/mrbbc/host_io/shared.rb forks).
T = Struct.packed(a: :u8, b: :i8, c: :u16, d: :i16, e: :u32, f: :i32, g: :u64, h: :i64, x: :f32, y: :f64)
def try
  yield
rescue => e
  "#{e.class}: #{e.message}"
end
MEMBERS = %i[a b c d e f g h]
out = []
own = T.new
view = T.array(3)[1]
off = T.array_from("\0" * 60 + "\1" * T.bytesize, 60)[0]
shared = T.shared(3)
[own, view, off, shared[1]].each do |r|
  r.atomic_set(:a, 1)
  out << MEMBERS.map { |m| [r.atomic_set(m, 100), r.fetch_add(m, 20), r.atomic_get(m), r.fetch_add(m, -119), r[m]] }
  out << MEMBERS.map { |m| [r.compare_and_set(m, 1, 77), r.compare_and_set(m, 1, 78), r.atomic_get(m)] }
  out << [r.fetch_add("a", 1), r.fetch_add(0, 1), r.atomic_get(-10), r.a]
  # the ends of the ranges: the sum is checked, and a member it does not fit stays
  %i[a c e].each_with_index { |m, i| r[m] = 256**(1 << i) - 1 }
  %i[b d f].each_with_index { |m, i| r[m] = -(256**(1 << i)) / 2 }
  r.g = 2**64 - 1
  r.h = -2**63
  out << MEMBERS.map { |m| [r.atomic_get(m), try { r.fetch_add(m, m == :g || r[m] > 0 ? 1 : -1) }, r[m]] }
  out << [r.compare_and_set(:g, 2**64 - 1, 2**64 - 2), r.fetch_add(:g, -2**63), r.g, r.fetch_add(:g, -5), r.fetch_add(:h, 2**63 - 1), r.h]
  r.e = 0
  out << [try { r.fetch_add(:e, -1) }, try { r.fetch_add(:g, -2**63) }, try { r.fetch_add(:e, 2**64) }, try { r.fetch_add(:g, 2**63) }]
  out << [try { r.fetch_add(:x, 1) }, try { r.atomic_get(:y) }, try { r.fetch_add(:e, 1.0) }, try { r.fetch_add(:e, nil) }]
  out << [try { r.atomic_set(:a, 256) }, try { r.atomic_set(:a, "1") }, try { r.compare_and_set(:a, 256, 1) }, try { r.compare_and_set(:a, 1, nil) }]
  out << [try { r.atomic_get(:zz) }, try { r.fetch_add(10, 1) }, r.to_a]
end
# a frozen one is read only
own.freeze
out << [own.atomic_get(:e), try { own.atomic_set(:e, 1) }.class, (own.fetch_add(:e, 1) rescue $!.class), (own.compare_and_set(:e, 0, 0) rescue $!.class)]
# a shared array does what any packed array does
s = T.shared(4)
out << [s.size, s.length, s.class, s[4], s[-1].to_a, s.to_bytes == "\0" * (4 * T.bytesize)]
s[2].a = 5
s[2].y = 1.5
v = s[2]
s[3] = T.new(9, 8, 7, 6, 5, 4, 2**63, 2, 1.0, 0.5)
s[0] = s[3]
v.fetch_add(:a, 1)
out << s.to_a.map(&:to_a)
s.each_with_index { |r, i| r.d = i }
s.each { |r| r.d += 1 }
out << [s.to_a.map(&:d), v.a, v == s[2]]
copy = s.dup
copy[2].fetch_add(:a, 10)
one = s[2].dup
one.a = 40
out << [copy[2].a, s[2].a, one.a, copy.size]
out << [T.shared(0).size, T.shared(0)[0], try { T.shared(-1) }, try { T.shared("1") }, try { T.shared(nil) }]
frozen = T.shared(2).freeze
out << [(frozen[0].fetch_add(:a, 1) rescue $!.class), try { frozen[0] = own }[0, 12], frozen[1].atomic_get(:a)]
# a view keeps the memory of an array that is gone, and memory nothing uses goes
last = nil
i = 0
while i < 30
  a = T.shared(300)
  a[299].g = i
  last = a[299] if i == 20
  i += 1
end
a = nil
GC.start
out << [last.g, last.fetch_add(:g, 1), last.atomic_get(:g)]
out
