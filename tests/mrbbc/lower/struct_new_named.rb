# Struct.new with a class name first, Ruby 1.8's form that old scripts keep: the members follow the String.
Point = Struct.new("Point", :x, :y)
pt = Point.new(1, 2)
pt.y = 5
Plain = Struct.new(:a)
[pt.x, pt.y, Point.new(3, 4) == Point.new(3, 4), Point.members, Plain.new(7).a]
