# [d].pack("f").unpack1("f"): the double rounded to the nearest float32 (an overflow is an infinity). Compared as booleans,
# as the Float printing of this runtime is not CRuby's shortest form.
a = [1.0 / 3].pack("f").unpack1("f")
b = [1e40].pack("f").unpack1("f")
c = [2.5].pack("f").unpack1("f")
[a == 0.3333333432674408, b > 1.0e38, c == 2.5, [2.5].pack("f").size]
