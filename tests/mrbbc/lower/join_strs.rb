# Array#join of Strings only is made in one piece (join_strs); any other item goes through the general path. What the result
# knows of its bytes (ASCII only) must not outlive a change of them.
class Str < String
  def to_s = "sub"
end
class Obj
  def to_s = "obj"
end
def j(a, s = nil) = a.join(s)
def tree(x) = x.is_a?(Array) ? "(" + x.map { |y| tree(y) }.join(" ") + ")" : x
r = []
[["a"], ["a", "b"], ["", ""], [""], [], ["ab", "", "cd"], ["x" * 40, "y" * 40, "z"], ["é", "b"], ["b", "é"]].each do |a|
  r << j(a) << j(a, "") << j(a, ",") << j(a, ", ") << j(a, "é")
end
r << j(["a", 1, :b, nil, 2.5], "-") << j([1, "a"], "-") << j(["a", ["b", ["c", "d"]], "e"], "+") << j([Obj.new, "a"], " ")
r << j(["a", Obj.new], " ")
r << tree(["module", ["fn", "main", ["ret", "int"]], [], ["x" * 30, ["y" * 30]]])
# the result, its sums and its slices, changed after the join
t = j(["abc", "def"], " ")
u = t + "!"
t << "é"
u << "é" << "x"
r << t << u << t.size << u.size << (t + u).size << j([t, u], "|").size
v = "abcdefghijklmnopqrstuvwxyz" + "é"
w = j(["q" * 100, "é" * 100], "")
r << v.size << v << w.size << (w[0, 100] + w[0, 2]).size << j([w, w]).size
z = j(["one", "two"], ",")
z.concat("é")
r << z << (z + "a").size
a = ["p", "q"]
b = j(a, "-")
b << "!"
r << a << b
def err_of
  yield
rescue TypeError => e
  e.message
end
r << err_of { j(["a", "b"], 1) }
r << j([Str.new("in"), "a"], " ").size
r.map { |x| x.is_a?(String) ? x.bytes : x }
