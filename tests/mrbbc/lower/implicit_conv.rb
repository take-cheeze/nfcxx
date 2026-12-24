mixed = [1, nil]
# an argument with to_str, to_ary, to_hash or to_int is converted as CRuby converts it
class S
  def to_str = "ab"
end
class A
  def to_ary = [1, 2]
end
class I
  def to_int = 2
end
class H
  def to_hash = { a: 1 }
end
class Bad
  def to_str = 3
end
def msg
  yield
rescue ArgumentError, TypeError => e
  e.message
end
def y = yield(A.new)
s, a, i, h = S.new, A.new, I.new, H.new
b, *c = a
d, (e, f) = 0, a
[b, c, e, f, y { |p, q| [p, q] }, y { |p, *q| [p, q] }, y { |p| p.class },
 ["x" + s, "xabyab".sub("ab", s), "abab".delete_prefix(s), "a".ljust(5, s), "xaby".split(s), "xabab".count(s), "xaby".index(s)],
 [[0] + a, [a, [3]].flatten, [0].concat(a), [[1, 2]].include?(a), [3, 1].zip(a), [a].to_h],
 ["abcd"[i], "abcd"[1, i], [5, 6, 7][i], [5, 6, 7][0, i], [5, 6, 7].first(i), "ab" * i, [1, 2, 3].rotate(i), Integer(i), 1 << i],
 [{ b: 2 }.merge(h), Hash(h), Hash[h]], [1, 2].pack(S.new.to_str.tr("ab", "C")).bytes, "ab".unpack("a" + "a"),
 msg { "x" + Bad.new }, msg { "x" + 1 }, msg { [1] + 1 }, msg { "x" * nil }, msg { [1].first("a") }, msg { {}.merge(1) },
 msg { 1 + nil }, msg { 1.5 * "a" }, msg { [3, "a"].sort }, msg { ["a", 3].max }, msg { mixed.min }, msg { [1, 2].sort { nil } },
 msg { 1 < "a" }, msg { 1.5 > :b }]
