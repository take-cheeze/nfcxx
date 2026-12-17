# A constant assigned in a Struct.new block belongs to the lexical scope; a Struct class is a constant like any other.
Point = Struct.new(:x, :y) do
  ORIGIN = :origin
  def o = ORIGIN
  def self.make = new(1, 2)
end
module Geo
  Pair = Struct.new(:a, :b)
  def self.pair = Pair.new(1, 2)
end
r = [Point.make.o, ORIGIN, Geo.pair.a]
Point = Struct.new(:z)
r << Point.new(3).z
r
