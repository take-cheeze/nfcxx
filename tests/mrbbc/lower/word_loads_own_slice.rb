# A program with a String#byteslice of its own, a class whose instances have one, and a String subclass with one: none may
# be read in place.
class String
  def byteslice(at, n) = "\x01\x02\x03\x04".b * (at + n)
end
class Buffer
  def byteslice(at, n) = [at, n]
end
class Array
  def unpack(format) = [:array, self, format]
end
def two(s, at)
  a, b = s.byteslice(at, 8).unpack("VV")
  [a, b]
end
[two("abcdefghij", 2), two(Buffer.new, 3)]
