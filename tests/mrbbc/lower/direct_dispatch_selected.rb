class Base
  def unique = 12
  def via_self = unique
  def overridden = 15
end
class Child < Base
  def overridden = 25
end
base = Base.new
child = Child.new
[base.unique, child.via_self, base.overridden, child.overridden]
