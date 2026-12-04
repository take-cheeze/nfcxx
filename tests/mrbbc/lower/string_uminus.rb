s = "a\0\xff".b
frozen = -s
s.setbyte(0, 98)
[frozen.bytes, s.bytes, frozen.frozen?, s.frozen?, frozen.equal?(-frozen)]
