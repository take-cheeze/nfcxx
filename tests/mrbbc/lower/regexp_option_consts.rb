# Regexp::IGNORECASE, EXTENDED and MULTILINE: the option bits of Regexp.new (as Discourse's TextCleaner builds a Unicode
# whitespace pattern with Regexp::IGNORECASE).
re = Regexp.new("a b", Regexp::IGNORECASE | Regexp::EXTENDED)
dot = Regexp.new("a.b", Regexp::MULTILINE)
result = [Regexp::IGNORECASE, Regexp::EXTENDED, Regexp::MULTILINE, re.match?("XAB"), re.match?("a b"),
          dot.match?("a\nb"), Regexp.new("a.b").match?("a\nb"), re]
result
