# String patterns of sub, gsub, scan and split (matched as literals by a runtime without Onigmo), and Symbol blocks
s = "a.b|c.d*e (f) \\ g.h"
r = []
r << s.sub(".", "-")
r << s.gsub(".", "<\\0>")
r << s.gsub("*") { |m| "[#{m}#{$~[0]}]" }
r << s.scan(".")
r << s.split("|")
r << s.split(".")
r << "a,b,,c,,".split(",")
r << "a,b,,c,,".split(",", -1)
r << "a b  c".split(" ")
r << "héllo wörld".gsub("ö", "o")
r << "aaa".gsub("", "-")
r << "あいう".split("")
r << "あいう".scan("")
t = "x.y.z".dup
r << t.sub!(".", "!")
r << t.gsub!("q", "?")
r << t
r << "abcabc".scan("bc") { |m| r << m.upcase }
r << [[1, 2], [3]].map(&:size)
r << %w[b a].sort
r
