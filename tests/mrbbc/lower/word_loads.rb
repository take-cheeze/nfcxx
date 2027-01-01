# WORD_LOADS: a, b, c = s.byteslice(at, 24).unpack("q<q<q<") reads the words in place when s is a String and the place is
# inside it. The places at the ends, the values around the words' limits, mixed formats, the targets (locals, the place's own
# variable, instance variables, more or fewer than the words), and the receivers and arguments that take the calls
def three(s, at)
  a, b, c = s.byteslice(at, 24).unpack("q<q<q<")
  [a, b, c]
end
def mixed(s, at)
  a, b, c, d = s.byteslice(at, 18).unpack("vVl<Q<")
  [a, b, c, d]
end
def two(s, at)
  lo, hi = s.byteslice(at, 8).unpack("VL<")
  lo | hi << 32
end
def onto_place(s, at)
  at, n = s.byteslice(at, 8).unpack("VV")
  [at, n]
end
def other_size(s, at, n)
  a, b = s.byteslice(at, n).unpack("VV")
  [a, b]
end
def fewer(s, at)
  a, b = s.byteslice(at, 12).unpack("VVV")
  [a, b]
end
def more(s, at)
  a, b, c = s.byteslice(at, 8).unpack("VV")
  [a, b, c]
end
def kept(s, at)
  all = (a, b = s.byteslice(at, 8).unpack("VV"))
  [a, b, all]
end
def returned(s, at)
  a, b = s.byteslice(at, 8).unpack("VV")
end
def big(s, at)
  a, b = s.byteslice(at, 8).unpack("NN")
  [a, b]
end
class Holder
  def read(s, at)
    @a, @b = s.byteslice(at, 16).unpack("Q<q<")
    [@a, @b]
  end
end
def err
  yield
rescue => e
  e.class.to_s
end
r = []
buf = (1..32).to_a.pack("C*")
[0, 1, 7, 8, 9, 13, 14, 15, 23, 24, 25, 31, 32, 33, -1, -8, -24, -32, -33].each do |at|
  r << [err { three(buf, at) }, err { mixed(buf, at) }, err { two(buf, at) }, err { onto_place(buf, at) }, err { fewer(buf, at) },
        err { more(buf, at) }, err { kept(buf, at) }, err { returned(buf, at) }, err { big(buf, at) }, err { Holder.new.read(buf, at) }]
end
[0, 1, 127, 255, 0x7fff, 0x8000, 0xffff, 0x7fffffff, 0x80000000, 0xffffffff, 0x1fffffffffffffff, 0x2000000000000000,
 0x3fffffffffffffff, 0x4000000000000000, 0x7fffffffffffffff, 0x8000000000000000, 0xdfffffffffffffff, 0xe000000000000000,
 0xffffffffffffffff].each do |v|
  s = "\xee".b + [v, 5, v].pack("Q<Q<Q<") + "\xee".b
  r << three(s, 1) << mixed(s, 1) << mixed(s, 3) << two(s, 1) << two(s, 17) << Holder.new.read(s, 1) << Holder.new.read(s, 9)
end
r << other_size(buf, 0, 7) << other_size(buf, 0, 8) << other_size(buf, 0, 9) << other_size(buf, 28, 8) << other_size(buf, 0, 0)
r << err { other_size(buf, 33, 8) } << err { other_size(buf, 0, nil) }
r << err { two(buf, nil) } << err { two(buf, "1") } << two(buf, 2.9) << err { two(nil, 0) } << err { two([1, 2, 3, 4, 5], 0) }
r << err { two(:abcdefghij, 0) }
r << two("text of characters", 3) << two("\u3042\u3044\u3046", 1) << two("frozen text".freeze, 2) << three("0123456789abcdefghijklmnopqrstuv".byteslice(1, 30), 2)
r << err { two("", 0) } << err { two("1234567", 0) } << two("12345678", 0) << err { three("1", 0) }
shared = "0123456789abcdef0123456789abcdef0123456789abcdef".b
part = shared.byteslice(8, 30)
r << two(part, 0) << two(part, 22) << err { two(part, 23) } << three(part, 6) << three(part, 7)
sum = 0
300.times { |i| sum += two(shared, i % 41) ^ three(shared, i % 25).sum ^ mixed(shared, i % 31).sum }
r << sum
# in a loop that holds Floats unboxed, with the words' variables read after it and a jump right after the assignment
def looped(s, n, direct)
  i = 0
  f = 0.5
  t = 0
  x = y = z = 0
  while i < n
    if direct
      x, y, z = s.byteslice(i, 24).unpack("q<q<q<")
    else
      x = y = z = i
    end
    f = f * 1.5 + i
    t ^= x + y - z
    i += 1
  end
  [f, t, x, y, z]
end
r << looped(shared, 10, true) << looped(shared, 10, false) << looped(shared, 24, true) << err { looped(shared, 30, true) }
r
