# gsub and sub with a Regexp and a String replacement: \0 to \9 are the groups, and \\ is a backslash.
a = "hello world".gsub(/o/, "0")
b = "a1b22".gsub(/(\d+)/, "<\\1>")
c = "abc".sub(/b/, "[\\0]")
d = "abc".sub(/(b)/, "<\\1\\1>")
e = "abc".gsub(/b/, "\\\\")
f = "abc".gsub(/b/, "\\&")
g = "abc".gsub(/b/, "\\9")
[a, b, c, d, e, f, g]
