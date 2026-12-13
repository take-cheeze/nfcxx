# A superclass the program does not name statically (a Class.new result) refuses the gate: its instances keep the sends
# and their class tests still answer as CRuby's do.
class Plane; end
Base = Class.new(Plane)
class Inner < Base; end
i = Inner.new
r = []
r << i.is_a?(Plane)
r << i.is_a?(Inner)
r << i.instance_of?(Inner)
r << i.nil?
r << Plane.new.is_a?(Inner)
r
