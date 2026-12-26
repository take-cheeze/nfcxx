# PACKED_DIRECT on views: one site reads and writes, in place, ordinary instances, an array's records, a dup of one, records at an
# odd offset of a frozen String and a frozen array's; writes show in the buffer, and a frozen one raises.
R = Struct.packed(tag: :u8, n: :i32, big: :u64, w: :f64)
def bump(r)
  r.n += r.tag
  r.big += 1
  r.w = r.w * 2.0 + 0.5
  [r.tag, r.n, r.big, r.w]
rescue => e
  [e.class, r.tag, r.n, r.big, r.w]
end
arr = R.array(4)
4.times { |i| arr[i] = R.new(i + 1, -i, 2**62 - 2 + i, i * 0.25) }
one = R.new(9, 9, 2**63, 9.0)
raw = ("x" + arr.to_bytes).freeze
fz = R.array_from(raw, 1).freeze
list = [arr[0], one, arr[3], arr[1].dup, R.view(raw, 1 + R.bytesize), fz[2], arr[0]]
out = []
3.times { list.each { |r| out << bump(r) } }
sum = 0
5.times { arr.each { |r| r.n += 1; sum += r.n + r.tag } }
i = 0
while i < arr.size
  sum += arr[i].n * 1000
  i += 1
end
[out, sum, arr.to_a.map(&:to_a), one.to_a, arr.to_bytes == raw[1..], raw.bytesize]
