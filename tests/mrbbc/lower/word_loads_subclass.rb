# A String subclass with a byteslice of its own: its instances are not read in place, a plain String is.
class Words < String
  def byteslice(at, n) = "zyxwvutsrqponmlkjihg".byteslice(at, n)
end
def two(s, at)
  a, b = s.byteslice(at, 8).unpack("VV")
  [a, b]
end
[two(Words.new("0123456789abcdef"), 2), two("0123456789abcdef", 2), two(Words.new("0123456789abcdef"), 8)]
