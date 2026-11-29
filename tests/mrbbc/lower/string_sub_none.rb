# sub with no match gives the String itself, and gsub with no match gives a copy of it.
s = "abc"
t = s.sub(/x/, "y")
u = s.gsub(/x/, "y")
[t, u, "aaa".sub(/a*/, "x"), s]
