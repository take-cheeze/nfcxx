# A program that redefines String#setbyte: no send of it may take the in-place path.
class String
  def setbyte(i, v) = [:mine, bytesize, i, v]
end
def put(s, i, v) = s.setbyte(i, v)
s = "abc" + "d"
r = [put(s, 0, 65), s, s.setbyte(-1, 1), s]
r
