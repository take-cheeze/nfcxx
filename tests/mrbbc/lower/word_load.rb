# WORD_LOAD: s.byteslice(at, 4).unpack1("V") reads the word in place when s is a String and the place is inside it. The places
# at the ends, the values around the words' limits, the formats, and the receivers and arguments that take the calls
def u16(s, at) = s.byteslice(at, 2).unpack1("v")
def u32(s, at) = s.byteslice(at, 4).unpack1("V")
def l32(s, at) = s.byteslice(at, 4).unpack1("L<")
def s32(s, at) = s.byteslice(at, 4).unpack1("l<")
def u64(s, at) = s.byteslice(at, 8).unpack1("Q<")
def s64(s, at) = s.byteslice(at, 8).unpack1("q<")
def big(s, at) = s.byteslice(at, 4).unpack1("N")
def other(s, at, n) = s.byteslice(at, n).unpack1("V")
def err
  yield
rescue => e
  e.class.to_s
end
r = []
buf = (1..16).to_a.pack("C*")
[0, 1, 8, 9, 12, 13, 14, 15, 16, 17, -1, -4, -8, -16, -17].each do |at|
  r << [err { u16(buf, at) }, err { u32(buf, at) }, err { l32(buf, at) }, err { s32(buf, at) }, err { u64(buf, at) }, err { s64(buf, at) }, err { big(buf, at) }]
end
[0, 1, 127, 255, 0x7fff, 0x8000, 0xffff, 0x7fffffff, 0x80000000, 0xffffffff, 0x1fffffffffffffff, 0x2000000000000000,
 0x3fffffffffffffff, 0x4000000000000000, 0x7fffffffffffffff, 0x8000000000000000, 0xdfffffffffffffff, 0xe000000000000000,
 0xffffffffffffffff].each do |v|
  s = "\xee".b + [v].pack("Q<") + "\xee".b
  r << [u16(s, 1), u32(s, 1), s32(s, 1), u64(s, 1), s64(s, 1), u32(s, 5), s32(s, 5), u64(s, 2), s64(s, 2)]
end
r << other(buf, 0, 3) << other(buf, 0, 4) << other(buf, 0, 5) << other(buf, 14, 4) << other(buf, 0, 0) << err { other(buf, 17, 4) } << err { other(buf, 0, nil) }
r << err { u32(buf, nil) } << err { u32(buf, "1") } << u32(buf, 2.9) << err { u32(nil, 0) } << err { u32([1, 2, 3, 4, 5], 0) } << err { u32(:abcdefgh, 0) }
r << u32("text of characters", 3) << u32("\u3042\u3044\u3046", 1) << u32("frozen text".freeze, 2) << u64("abcdefghij".byteslice(1, 9), 1)
r << u32("", 0) << u64("1234567", 0) << s64("12345678", 0) << u16("1", 0)
shared = "0123456789abcdef0123456789abcdef0123456789abcdef".b
part = shared.byteslice(8, 30)
r << u32(part, 0) << u32(part, 26) << u32(part, 27) << u64(part, 22) << u64(part, 23)
sum = 0
300.times { |i| sum += u32(shared, i % 45) ^ s64(shared, i % 41) ^ u16(shared, i % 47) }
r << sum
# in a loop that holds Floats unboxed
def looped(s, n)
  i = 0
  f = 0.5
  t = 0
  while i < n
    t += s.byteslice(i * 4, 4).unpack1("V")
    f = f * 1.5 + i
    t ^= s.byteslice(i, 8).unpack1("q<")
    i += 1
  end
  [f, t]
end
r << looped(shared, 10)
r
