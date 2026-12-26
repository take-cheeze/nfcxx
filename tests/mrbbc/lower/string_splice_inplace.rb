# String#[]=(start, length, value) of as many bytes as it replaces writes in place: a copy, a slice and a literal that shared
# the bytes keep theirs, a binary String counts bytes, a UTF-8 one characters, and the String itself may be the value.
def patch(s, at, v)
  s[at, v.bytesize] = v
  s
end
long = "0123456789" * 12
copy = long.dup
part = long[20, 60]
patch(long, 25, "ABCDE")
bin = "\0".b * 100
view = bin.byteslice(0, 80)
patch(bin, 50, [0xffee, 7].pack("V2"))
bin[-4, 4] = "\xff\xfe\xfd\xfc".b
wide = "aéböcü" * 10
wide[1, 1] = "ñ"
wide[3, 2] = "xyz"
whole = "same length as itself, in a buffer of its own......"
whole[0, whole.size] = whole
lit = -> { "a literal of the program, long enough to have a buffer" }
one = lit.call
one[0, 1] = "A"
frozen = begin
  "abc".freeze[0, 1] = "z"
rescue => e
  e.class
end
[long, copy == "0123456789" * 12, part == copy[20, 60], bin.bytes.each_slice(10).map(&:sum), view.bytes.sum, bin.size, wide.bytes.sum, whole,
 one, lit.call, frozen]
