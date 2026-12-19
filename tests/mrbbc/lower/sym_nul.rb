# String#to_sym of a String with a NUL byte: the symbol's to_s, name, inspect and size give the NUL back
s = "a\0b".to_sym
t = :"x\0"
v = "\0"
i = :"a#{v}b"
h = { s => 1 }
[s.to_s, s.to_s.bytes, s.name.bytes, s.inspect, s.size, "a\0b".intern.equal?(s), s == :"a\0b", h["a\0b".to_sym], t.to_s.bytesize,
 t.inspect, "a\0b".to_sym.to_s.bytesize, :a.to_s, "\0".to_sym.inspect, i.to_s.bytes, i == s]
