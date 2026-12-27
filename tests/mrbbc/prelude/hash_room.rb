# The pairs of a small Hash are in its own cell until it grows; the Regexps of String patterns are kept.
def kw(**o) = o
def churn(n) = n.times { |i| { a: i, "b#{i}" => [i] * 9 } }

lit = { a: 1, b: 2, c: 3 }
churn(50)
9.times { |i| lit["k#{i}"] = "v#{i}" * 3 }
churn(50)
p lit, lit.size, lit["k8"], lit[:c]

eight = { 1 => "a", 2 => "b", 3 => "c", 4 => "d", 5 => "e", 6 => "f", 7 => "g", 8 => "h" }
copy = eight.dup
eight[9] = "i"
copy.delete(1)
copy[10] = "j"
copy[11] = "k"
churn(50)
p eight, copy, copy.keys, eight.values

nine = { 1 => 1, 2 => 2, 3 => 3, 4 => 4, 5 => 5, 6 => 6, 7 => 7, 8 => 8, 9 => 9 }
p nine.dup.merge(10 => 10), nine.size

empty = {}
e2 = empty.dup
e3 = empty.clone
e2[:x] = 1
churn(20)
p empty, e2, e3, empty.equal?(e3)
40.times { |i| empty[i] = i * i }
p empty.size, empty[39], empty.sum { |_, v| v }

o = kw(a: 1, b: "two")
o2 = kw(**o, c: 3)
o[:z] = 26
churn(20)
p o, o2, kw

class Opts < Hash
  attr_accessor :tag
end
s = Opts.new
s.tag = "t"
s[:a] = 1
t = s.dup
12.times { |i| t[i] = i }
churn(20)
p s, t.size, t.class, t.tag, s.tag

h = { b: 1, a: 2 }
h.replace(c: 3)
h.compare_by_identity
h.clear
h[:q] = 1
p h, h.to_a
p h.frozen?, { a: 1 }.freeze.dup.tap { |d| d[:b] = 2 }

words = %w[a.b c.d a+b x]
20.times do
  r = words.map { |w| w.gsub(".", "-").sub("+", "p") }
  raise r.inspect unless r == %w[a-b c-d apb x]
end
churn(50)
p "1.2.3".split("."), "a|b".gsub("|", "."), "aXbX".scan("X"), "a.b".gsub(".") { $~[0] * 2 }, $~.pre_match
80.times { |i| raise i.to_s unless "x#{i}y".sub("#{i}", "") == "xy" }
p "héé".gsub("é", "e"), "é\xff".b.gsub("\xff".b, "").bytes
