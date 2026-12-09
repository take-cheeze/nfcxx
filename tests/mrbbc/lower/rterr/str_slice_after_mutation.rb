# String#[start, length] after a String that was sliced as ASCII takes a non-ASCII byte: the cached ASCII answer is dropped,
# so the slice is refused as for any non-ASCII String (its characters are not its bytes)
s = "abc" * 20
s[3, 2]
s.setbyte(0, 0xC3)
s[3, 2]
