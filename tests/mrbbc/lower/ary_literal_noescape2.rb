# Literal arrays whose only use is a blockless builtin right after them (sum, first, last, size, length, empty?) or an
# index (GETIDX of a constant or of a register): the lowering makes no array. The results and errors are the builtin's.
def pick(a, b, i) = [a, b][i]
def tri(a, b, c, i) = [a, b, c][i]
def lits(a, b)
  [[a, b].sum, [a, b, 3].sum, [a].first, [a, b].first, [a, b, 7].last, [a].last, [a, b].size, [a, b, 9].length,
   [a].empty?, [a, b][0], [a, b][1], [a, b][2], [a, b][-1], [a, b][-2], [a, b][-3], [a, b, a + b][-1]]
end
def strs(a, b) = [[a].first, [a, b].first, [a, b].last, [a, b].size, [a, b].empty?, [a, b][1], [a, b][-2], [b, a, b][3]]
r = []
r << lits(1, 2)
r << strs("x", nil)
r << [pick(1, 2, 0), pick(1, 2, 1), pick(1, 2, 2), pick(1, 2, -1), pick(1, 2, -2), pick(1, 2, -3)]
r << [tri(:a, :b, :c, 1), tri(:a, :b, :c, 0..1), tri(:a, :b, :c, 1..), tri(:a, :b, :c, 5..)]
r << [[1, 2].sum + 0, [-5, 5, 1].sum]
i = 1
x = [i, 2][i]
y = [i, 2, i + 2][i + 1]
z = [3, i][0]
r << [x, y, z]
k = 0
t = 0
while k < 10
  t += [k, 1].sum + [k, 2].last + [k, 3][k % 2] + [k].size
  k += 1
end
r << t
r
