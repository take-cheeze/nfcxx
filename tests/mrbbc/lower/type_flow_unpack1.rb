# TYPE_FLOW, UNPACK1_KINDS and INT_ITER_DROP: what unpack1 of a literal format gives (a number, or nil past the end of the
# String), and the blocks of times/upto/downto on a receiver nothing is known of, whose value the builtin drops
Pt = Struct.new(:x, :y)
class Lump
  def initialize(data)
    @pts = []
    (data.size / 4).times do |i|
      off = i * 4
      @pts << Pt.new(data[off, 2].unpack1('s<'), data[off + 2, 2].unpack1('v'))
    end
    0.upto(data.size - data.size) { |i| @first = @pts[i] }
    @short = data[data.size, 2].unpack1('s<')
    @none = data.unpack1('v0')
    @star = "".unpack1('l*')
    @big = "\xff\xff\xff\xff".unpack1('V')
    @quad = "\xff\xff\xff\xff\xff\xff\xff\xff".unpack1('Q')
    @flt = [1.5].pack('e').unpack1('e')
    @str = data.unpack1('a2')
    @two = data.unpack1('x2v')
  end
  def go
    out = []
    @pts.each { |p| out << p.x + 1 << p.y * 2 << p.x.class }
    i = 0
    while i < @pts.size
      out << @pts[i].x - @pts[i].y
      i += 1
    end
    out << @first.x + 1 << @short.inspect << @none.inspect << @star.inspect << @big + 1 << @quad + 1 << @flt + 1
    out << @str << @two << @short.nil?
  end
end
fmt = 'a3'
[Lump.new("\x01\x00\x02\x00\xfe\xff\xfd\xff".b).go, "abcd".unpack1(fmt) + "!"]
