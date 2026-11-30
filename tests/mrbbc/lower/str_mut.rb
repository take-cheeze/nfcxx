s = "abc\n"
t = "abc\r\n"
u = "abc\r"
["abc".chomp, s.chomp, t.chomp, u.chomp, "abc".chomp("c"), "abc".chomp(""), "abc\n\n".chomp(""), "".chomp, "abc".chop, t.chop, "".chop, "a".chop, "  abc  ".strip, "  abc  ".lstrip, "  abc  ".rstrip, " \t\n\v\f\rx \t\n".strip, "".strip, "abc".strip, "aBc".downcase, "aBc".upcase, "aBc".capitalize, "aBc".swapcase, "ABC".downcase, "abc".upcase]
