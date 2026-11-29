# Regexp.new with a String pattern and an Integer option: its source, and the value of ===.
r = Regexp.new("ab+c")
s = Regexp.new("a(b)c", 1)
t = Regexp.new("x y", 2)
r.source + "," + s.source + "," + t.source + "," + Regexp.new("q").source
