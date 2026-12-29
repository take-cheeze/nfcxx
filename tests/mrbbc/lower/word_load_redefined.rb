# A program with a String#unpack1 of its own: no byteslice of a word may be read in place.
class String
  def unpack1(format) = "<#{self}:#{format}>"
end
def u32(s, at) = s.byteslice(at, 4).unpack1("V")
[u32("abcdefgh", 2), u32("abcdefgh".b, 0)]
