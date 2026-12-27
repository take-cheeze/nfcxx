# A program with a String#bytesplice of its own, and a class whose instances have one: neither may be the store.
class String
  def bytesplice(at, n, s) = [:mine, bytesize, at, n, s.bytes]
end
class Buffer
  def bytesplice(at, n, s) = [:buffer, at, n, s.bytes]
end
def put(s, at, v) = s.bytesplice(at, 4, [v].pack("V"))
[put("abcdefgh".b + "", 2, 65), put(Buffer.new, 0, 66)]
