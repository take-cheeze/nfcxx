# Array#[] and Array#[]= of an Integer index, and Array#size and length, run inline in the lowered code when the receiver
# is an Array (emit_ary_get, emit_ary_set, emit_ary_size); everything else takes the runtime's path. The program defines
# no [], []= or size, so the inline paths are on (ary_index_shadow.rb has a class that defines them).
def get(a, i) = a[i]
def set(a, i, v)
  a[i] = v
end
def len(a) = [a.size, a.length]

a = [10, 20, 30]
r = []
# in range, negative, out of range on both sides, GETIDX0
r << [get(a, 0), get(a, 2), get(a, -1), get(a, -3), get(a, 3), get(a, -4), get(a, 100), a[0], [][0]]
# a Float key, a big index, a String and a Hash receiver, a Range index
r << [get({1.5 => :f}, 1.5), get(a, 2**40), get(a, -(2**62)), get("hello", 1), get("hello", -1), get({1 => :one}, 1),
      get({}, 1), get(Hash.new(5), 0)]
r << [get(a, 0..1), get(a, -2..)]
# []= in range, negative, past the end (grows), a Hash
b = [1, 2, 3]
set(b, 0, :x)
set(b, -1, :z)
set(b, 5, :w)
h = {}
set(h, :k, 1)
set(h, 0, 2)
r << [b, h, (b[1] = 7), b]
# a loop that reads and writes
v = [0, 0, 0, 0]
i = 0
while i < 40
  v[i % 4] += v[(i + 3) % 4] + i
  i += 1
end
r << v
# size and length of an Array, a String, a Hash
r << [len([]), len([1, 2]), len("abc"), len({a: 1}), len(v), [].size]
# elements that are objects, nil, Floats, and an Array of Arrays
m = [[1.5, nil], [:s, "t"]]
r << [m[0][0], m[0][1], m[1][0], m[1][1], m[-1][-2]]
# a frozen Array still reads inline; its []= raises
f = [1, 2].freeze
r << [get(f, 1), f.size]
begin
  set(f, 0, 9)
rescue => e
  r << e.class
end
r << f
# the item of an index is i or, for a negative i, i + size (open_if_element): the edges on both sides, and []= before the
# start; a String's bytes the same way
def gb(s, i) = s.getbyte(i)
def sb(s, i, v) = s.setbyte(i, v)
c = [1, 2, 3]
early = begin
  set(c, -4, 0)
rescue IndexError => x
  x.class
end
set(c, -3, :first)
r << [early, c, get(c, -3), get(c, -4), get(c, 3), get([], -1)]
s = "abc".dup
sb(s, -1, 90)
r << [gb(s, -1), gb(s, -3), gb(s, -4), gb(s, 2), gb(s, 3), s]
r
