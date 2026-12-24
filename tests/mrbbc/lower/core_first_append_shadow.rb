# CORE_FIRST does not hold for <<, getbyte and clear where the program has a definition a core value can reach: a reopened
# Integer, a subclass of String, and a top-level def.
class Integer
  def <<(n) = "shl #{n}"
end
class Name < String
  def getbyte(i) = "name #{i}"
end
def clear = :top_level
class Out
  def <<(v) = v
  def getbyte(i) = i
  def clear = nil
end
def byte(s, i) = s.getbyte(i)
def app(x, v) = x << v
def wipe(x) = x.clear
r = [app(1, 4), app([1], 2), app(Out.new, 3), byte("a", 0), byte(Name.new("a"), 0), byte(Out.new, 8)]
r << wipe([1]) << wipe(Out.new) << clear
r
