# JOIN_OWN: a join that is only appended to a new String, with the core's join.
def sx(x) = x.is_a?(Array) ? "(#{x.map { |y| sx(y) }.join(' ')})" : x.to_s
def tx(x) = x.is_a?(Array) ? "(" + x.map { |y| tx(y) }.join(" ") + ")" : x.to_s
t = [:a, [1, 2.5, []], "s", [nil, [["é"]]]]
puts sx(t), tx(t), sx([]), tx([])
def j0(x) = "<" + x.join + ">"
def j1(x) = "<#{x.join}|#{x.join(', ')}>"
def js(x, s) = "<" + x.join(s) + ">"
p j0(%w[a b]), j1(%w[a b]), j0([1, :b, nil, 2.5, [3, ["x"]]]), j1([1, "b"])
p js(%w[a b c], "--"), js(%w[a b c], ""), js(%w[a b c], nil), js([], "x")
puts js(["é", "a"], "ü")
w = %w[x y]
r = js(w, ",")
p r, w, js(w, w[0]), w
class Noisy
  def initialize(l) = @l = l
  def to_s
    @l << "s"
    "N"
  end
end
log = []
p "[" + ["a", Noisy.new(log), "b"].join("+") + "]", log
def bad(x, s) = "<" + x.join(s) + ">"
[[%w[a b], 5], [7, ","], [nil, ","]].each do |x, s|
  bad(x, s)
rescue TypeError, NoMethodError => e
  p e.class
end
class Words < Array
end
words = Words.new
words << "a" << "b"
p js(words, ";")
a = ["q"]
a << a.dup
p js(a, "/")
def keep(x)
  s = "k" + x.join(",")
  t = s
  t << "!"
  [s, t]
end
p keep(%w[1 2])
