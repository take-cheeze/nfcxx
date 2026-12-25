# A def in a block that instance_exec or instance_eval runs is the object's own; in a block of the program it is Object's
class O; def draw(&b) = instance_exec(&b); def patch(*) = :orig; def get = patch(1); end
o = O.new
o.draw { def patch(*) = :mine
  p get }
p o.get, O.new.get, o.singleton_methods
l = lambda { def top_helper(x) = x + 1 }
l.call; p top_helper(2)
class Z; def r = instance_eval { def in_ev = [:ev, self.class]; in_ev }; end
z = Z.new; p z.r, z.in_ev, (Z.new.in_ev rescue :none)
