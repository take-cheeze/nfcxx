# WORD_STORE: s.bytesplice(at, 4, [v].pack("V")) is one store when s is a binary String of its own and the place is inside it. The
# places at the ends, the values around the words' limits, Bignums and what is no Integer, and the receivers that take the calls
def put4(s, at, v) = s.bytesplice(at, 4, [v].pack("V"))
def put8(s, at, v) = s.bytesplice(at, 8, [v].pack("Q<"))
def signed(s, at, v)
  s.bytesplice(at, 4, [v].pack("l<"))
  s.bytesplice(at + 4, 8, [v].pack("q<"))
  s.bytesplice(at + 12, 4, [v].pack("L<"))
end
def short(s, at, v) = s.bytesplice(at, 2, [v].pack("V"))
def err
  yield
rescue => e
  e.class.to_s
end
r = []
buf = "\0".b * 16
[0, 1, 12, 13, 16, -4, -16, 17, -17].each { |at| r << err { put4(buf, at, 0x01020304).bytes } }
buf = "\0".b * 16
[1, -1, 127, 128, 0x7fffffff, 0x80000000, 0xffffffff, 0x100000000, 0x3fffffff, 0x40000000, -0x40000000, -0x40000001, 1 << 62, (1 << 63) - 1, -(1 << 63)].each do |v|
  r << put4(buf, 2, v).bytes << put8(buf, 5, v).bytes << signed("\1".b * 16, 0, v).bytes
end
r << err { put8(buf, 0, (1 << 64) - 1).bytes } << err { put4(buf, 0, 1 << 70) } << err { put4(buf, 0, nil) } << err { put4(buf, 0, "1") } << err { put4(buf, 0, 2.9).bytes }
r << short("abcdef".b + "", 1, 0x41424344) << put4("text here" + "", 1, 0x41424344) << err { put4("abcdefgh".b.freeze, 0, 1) }
r << put4(buf, 0, 7).equal?(buf) << err { put4(nil, 0, 1) } << err { put4([1, 2], 0, 1) } << err { put4(buf, nil, 1) } << buf.bytes
shared = "0123456789abcdef0123456789abcdef0123456789abcdef".b
part = shared.byteslice(8, 40)
put4(part, 0, 0x41414141)
literal = "a literal that is never changed".b
put4(literal, 0, 0x42424242)
r << shared << part << literal << "a literal that is never changed"
sum = 0
200.times { |i| sum += put8(buf, i % 9, i * 0x0101010101010101 % (1 << 62)).getbyte(i % 16) }
r << sum << buf.bytes
r
