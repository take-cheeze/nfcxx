# Regexp#match and match? with a start position: \G sees it, a negative one counts from the end, one outside is nil / false
def parts(m)
  m && [m[0], m[1], m[2]]
end
rx = Regexp.new("\\G(?:(\\w+)-(\\d+))", 0)
r = []
r << parts(rx.match("cave-42", 0)) << parts(rx.match("xx cave-42", 3)) << rx.match("xx cave-42", 2) << rx.match("cave-42", 9)
r << parts(rx.match("cave-42", -7)) << rx.match?("xx cave-42", 3) << rx.match?("xx cave-42", 0) << rx.match?("a", 5)
r << /b+/.match("abbbc", 2)[0] << /b+/.match("abbbc", 2).begin(0) << "abbbc".match(/b+/, 3)[0]
r
