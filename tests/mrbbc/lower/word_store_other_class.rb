# Another class's bytesplice does not take String's away, and is called for its own instances
class Buffer
  def bytesplice(at, n, s) = [:buffer, at, n, s.bytes]
end
def put(s, at, v) = s.bytesplice(at, 4, [v].pack("V"))
[put("abcdefgh".b + "", 2, 65).bytes, put(Buffer.new, 0, 66)]
