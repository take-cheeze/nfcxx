# Array literals: one allocation of the exact size, the items inline for a small one (mrbbc_ary_lit); a literal whose only
# use is a blockless min or max right after is never made (mrbbc_vals_minmax). An inline array still grows, shrinks and
# is copied as any other, and the fused min and max keep the builtin's comparisons and its first of equal elements.
def lo(a, b) = [a, b].min
def hi(a, b, c) = [a, b, c].max
a = [1, 2, 3]
a << 4
a.push(5, 6, 7, 8, 9, 10)
b = [7]
b.shift
b << 8
c = []
c << 1
d = [[1, 2], [3, 4]]
e = [1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11]
e.pop
f = [3, 1]
g = f.dup
g[0] = 0
x = 5
y = [x, x + 1].max
z = [x, 2.5].min
w = ["pear", "fig"].max
v = [:b, :a].min
eq = [1, 1.0].min
k = 0
3.times { |i| k += [i, 1].max }
[a, b, c, d, e, f, g, lo(3, 2), lo(2, 3), hi(1, 9, 4), hi("a", "c", "b"), y, z, w, v, eq, k, [x, 4].max.class]
