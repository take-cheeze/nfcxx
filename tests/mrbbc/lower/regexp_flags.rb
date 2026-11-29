# The flags of a Regexp (IGNORECASE 1, EXTENDED 2, MULTILINE 4) print in mruby's order: m, i, x.
a = Regexp.new("x", 7)
b = Regexp.new("y", 0)
c = Regexp.new("z", 4)
[a, b, c, Regexp.new("w", 2)]
