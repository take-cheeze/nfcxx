# A program with a String#unpack of its own: no byteslice of words may be read in place.
class String
  def unpack(format) = [self, format]
end
def two(s, at)
  a, b = s.byteslice(at, 8).unpack("VV")
  [a, b]
end
[two("abcdefghij", 2), two("abcdefghij".b, 0)]
