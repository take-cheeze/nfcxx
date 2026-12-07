s = "abc"
t = s + "d\n\"'"
result = (s, t, len(t), s * 2, s[1], s[::-1], s == "abc", s < "abd", str(12) + str(1.5), repr(None) if False else None)
