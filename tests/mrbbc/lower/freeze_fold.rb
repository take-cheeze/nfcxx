# FREEZE_FOLD: the class tests of receivers the facts prove (a Plane, a Tile, a Wood instance; a bool) fold to their answer.
class Plane; end
class Tile < Plane; end
class Other; end
class Wood < Other; end
a = Plane.new
t = Tile.new
o = Wood.new
r = []
r << a.nil?
r << a.is_a?(Plane)
r << a.is_a?(Tile)
r << a.instance_of?(Plane)
r << a.instance_of?(Tile)
r << a.is_a?(Other)
r << t.is_a?(Plane)
r << t.kind_of?(Plane)
r << t.instance_of?(Plane)
r << t.is_a?(Tile)
r << o.is_a?(Plane)
r << o.instance_of?(Other)
r << o.is_a?(Tile)
r << o.kind_of?(Other)
r << t.frozen?
r << true.frozen?
r << false.nil?
r
