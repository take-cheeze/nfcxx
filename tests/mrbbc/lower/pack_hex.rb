# Array#pack with H and h (hex digits to bytes, high or low nibble first; a short count, an odd count and letters) and m
# (base64: m0 one line, m lines of 45 bytes, mN lines of N / 3 * 3 bytes).
r = [["0aFf"].pack("H*").bytes, ["0aFf"].pack("h*").bytes, ["abc"].pack("H*").bytes, ["12"].pack("H")]
r << ["1234"].pack("H6").bytes << ["4142", 1].pack("H*C").bytes
r << ["hello"].pack("m0") << ["hi"].pack("m") << ["a" * 50].pack("m") << ["abcdefg"].pack("m3") << [""].pack("m") << ["ab"].pack("m0")
r
