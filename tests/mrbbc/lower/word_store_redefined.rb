# A program with an Array#pack of its own: no bytesplice of a packed Integer may be the store.
class Array
  def pack(format) = "<#{first}:#{format}>"
end
def put(s, at, v) = s.bytesplice(at, 4, [v].pack("V"))
[put("abcdefgh".b + "", 2, 65), put("abcdefgh".b + "", 0, 66)]
