# A subclass of String with a byteslice or an unpack1 of its own, beside Strings that are read in place; another class's
# byteslice is called for its own instances
class Reversed < String
  def byteslice(at, n) = reverse.byteslice(at, n)
end
class Loud < String
  def unpack1(format) = [:loud, to_s, format]
end
class Plain < String
end
class Buffer
  def byteslice(at, n) = "wxyz".byteslice(at, n)
end
def u32(s, at) = s.byteslice(at, 4).unpack1("V")
r = [u32("abcdefgh", 0), u32(Reversed.new("abcdefgh"), 0)]
loud = u32(Loud.new("abcdefgh"), 0)
r << (loud.is_a?(Array) ? [loud[0], loud[2]] : loud)
r << u32(Plain.new("abcdefgh"), 1) << u32(Buffer.new, 0) << u32("abcdefgh", 4)
r
