# String#[start, length] after a String that was sliced as ASCII takes a non-ASCII byte: the cached ASCII answer is dropped,
# and the slice is the characters of the broken UTF-8 string (CRuby's value: the pinned mruby counts bytes)
s = "abc" * 20
s[3, 2]
s.setbyte(0, 0xC3)
s[3, 2]
