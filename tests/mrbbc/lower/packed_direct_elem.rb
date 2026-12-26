# PACKED_ELEM: `array[i].member` reads a packed array's record without a view: every index (negative, out of range, no Integer),
# receivers that are Arrays, Hashes, nil and a program class with its own [], a Float used by an operator, an f32, a Bignum,
# a member whose name another method of the program has, and a class made again by the same site.
R = Struct.packed(t: :i8, n: :i32, big: :u64, s: :f32, w: :f64, own: :u16)
class Other
  def [](i) = R.new(i, i, i, i, i, i)
  def own = 5
end
def try
  yield
rescue => e
  e.class
end
def read(a, i)
  [try { a[i].t }, try { a[i].n }, try { a[i].big }, try { a[i].s }, try { a[i].w }, try { a[i].own }]
end
def total(a)
  s = 0.0
  k = 0
  i = 0
  while i < a.size
    s += a[i].w * 2.0 - a[i].w
    k += a[i].n + a[i].t
    i += 1
  end
  [s, k]
end
def mk(v)
  c = Struct.packed(z: :u8, zz: :u32)
  a = c.array(2)
  a[1] = c.new(v, v * 3)
  a[1].zz + a[1].z
end
arr = R.array(5)
5.times { |i| arr[i] = R.new(-i, i * 100_000, 2**62 - 2 + i, i + 0.5, i * 1.25, i) }
out = [0, 3, 4, 5, -1, -5, -6, 1.0].map { |i| read(arr, i) }
out << read(arr.to_a, 2) << read({2 => arr[2]}, 2) << read(Other.new, 3) << read(nil, 0) << read("abc", 1)
out << total(arr) << total(arr.to_a) << mk(4) << mk(70)
arr[2].n = 7
x = arr[2]
x.n += 1
out << arr[2].n << [arr[1], arr[0]][1].n
out
