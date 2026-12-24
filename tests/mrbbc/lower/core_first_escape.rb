# CORE_FIRST at calls the escape analysis follows (a parameter as the receiver): a builtin given small Integers keeps nothing,
# one given an instance may (an Array's <<), so the instance is not made again in the same place.
class Rec
  attr_reader :at
  def initialize(at) = @at = at
  def getbyte(i) = @at + i
  def setbyte(i, v) = @at = i + v
  def bytesize = 0
  def <<(o)
    @at = o
    self
  end
  def include?(o) = @at.equal?(o)
  def push(o) = @kept = o
  def ==(o) = o.is_a?(Rec) && @at == o.at
end
def u16(s, i) = s.getbyte(i) | (s.getbyte(i + 1) << 8)
def set16(s, i, v)
  s.setbyte(i, v & 255)
  s.setbyte(i + 1, v >> 8)
end
def keep(list, i)
  r = Rec.new(i)
  list << r
  r.at
end
def keep2(list, i)
  r = Rec.new(i)
  list.push(r)
  list.include?(r) ? i : nil
end
def sums(list, s)
  n = 0
  200.times { |i| n += keep(list, i) + keep2(list, i) + Rec.new(i).at + s.bytesize }
  n
end
s = "\0" * 8
list = []
r = [set16(s, 0, 513), set16(s, 6, 65_535), u16(s, 0), u16(s, 6), u16(s, 1), s.getbyte(1)]
r << sums(list, s) << list.map { |e| e.at }.sum << list.size << list.uniq { |e| e.object_id }.size
o = Rec.new(5)
r << u16(o, 2) << set16(o, 1, 256) << o.at << keep(o, 3) << o.at.at << keep2(o, 4) << o.bytesize
r << (begin; u16(s, 7); rescue => e; e.class; end) << (begin; set16(s, 7, 1); rescue => e; e.class; end) << s.getbyte(7)
r << (begin; s.getbyte(Rec.new(1)); rescue => e; e.class; end) << (begin; set16("ab".freeze, 0, 1); rescue => e; e.class; end)
r << (begin; set16(nil, 0, 1); rescue => e; e.class; end) << (begin; u16([1], 0); rescue => e; e.class; end)
r
