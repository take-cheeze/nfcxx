# STRUCT_FLOW: the members of a Struct class have the kinds of what the program stores in them. Each read below is the
# member's value, through an Array, a writer, `[]=`, dup and a block.
module Geo
  Vertex = Struct.new(:x, :y)
  Seg = Struct.new(:v1, :v2, :name)
  Line = Struct.new(:flags, :tag) do
    def two_sided? = (flags & 4) != 0
    def sum = flags + tag
  end

  class Map
    attr_reader :vertices, :segs, :rows

    def initialize
      @vertices = []
      @segs = []
      @rows = []
      @vertices << Vertex.new(0, 0.5) << Vertex.new(10, 1.5) << Vertex.new(20, 2.5)
      @segs << Seg.new(0, 1, "s0") << Seg.new(1, 2, "s1")
      @rows << Line.new(4, 1) << Line.new(1, 2)
    end

    def span_of(seg) = @vertices[seg.v2].x - @vertices[seg.v1].x

    def run
      total = 0
      @segs.each { |s| total += span_of(s) + s[:v2] * 2 + s[0] }
      v = @vertices[1]
      v.x = v.x + 5
      v[:y] = v[:y] * 2.0
      d = @vertices[1].dup
      d.x += 100
      total += v.x + d.x + @vertices[1].x
      heights = @vertices.map { |p| p.y + 1 }
      two = 0
      @rows.each_with_index { |l, i| two += l.two_sided? ? l.sum : i }
      short = Seg.new(7)
      [total, heights, two, short.v1, short.v2, short.name, @segs.last.name + "!", v.to_a]
    end
  end
end
r = Geo::Map.new.run
m = Geo::Map.new
r << m.vertices.size << m.vertices[0].x + m.segs[0].v2
r
