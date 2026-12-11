# String#unpack and unpack1 of H and h: hex digits, high or low nibble first, with a count of nibbles or * (Discourse's
# Pbkdf2 gives the derived key as unpack1("H*"))
s = "\x12\xAB\x0F".b
r = [s.unpack1('H*'), s.unpack1('h*'), s.unpack('H3'), s.unpack('h2H2'), s.unpack1('H10'), ''.unpack1('H*')]
r
