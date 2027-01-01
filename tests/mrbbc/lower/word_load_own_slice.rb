# A program with a String#byteslice of its own, and a class whose instances have one: neither may be read in place.
class String
  def byteslice(at, n) = "\x01\x02\x03\x04".b * (at + n)
end
class Buffer
  def byteslice(at, n) = [at, n]
end
class Array
  def unpack1(format) = [:array, self, format]
end
def u32(s, at) = s.byteslice(at, 4).unpack1("V")
[u32("abcdefgh", 2), u32(Buffer.new, 3)]
