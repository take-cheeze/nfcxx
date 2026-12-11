class Base
  def selected = 12
  def via_self = selected
end
class Child < Base
  def selected = 25
end
base = Base.new
child = Child.new
[base.selected, child.selected, base.via_self, child.via_self]
