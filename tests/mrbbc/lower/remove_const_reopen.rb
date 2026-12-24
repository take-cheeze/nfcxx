# A class after remove_const of its name is a new class: the old one and its instances keep their methods and constants, the
# name is a NameError until it is defined again, and the classes in the old one do not belong to the new one.
class Item
  LIMIT = 3
  class Part
    def id = "part"
  end
  def initialize(a, b)
    @a = a
    @b = b
  end
  def one = @a + LIMIT
  def part = Part.new.id
end
module Tools
  class Saw
    def cut = "old"
  end
  module Kit; end
end
def probe
  yield
rescue NameError => e
  e.class.to_s
end
x = Item.new(1, 2)
old = Object.__send__(:remove_const, :Item)
gone = [probe { Item }, Object.const_defined?(:Item), x.one, x.part, old.new(4, 5).one, old::Part.new.id]
class Item
  attr_accessor :late
end
i = Item.new
i.late = 7
back = [i.late, x.one, x.part, old == Item, x.is_a?(Item), x.is_a?(old), i.respond_to?(:one), probe { Item::Part }, probe { Item::LIMIT }]
saw = Tools::Saw.new
Tools.__send__(:remove_const, :Saw)
Tools.__send__(:remove_const, :Kit)
miss = [probe { Tools::Saw }, probe { Tools::Kit }]
module Tools
  class Saw
    def bite = "new"
  end
end
Object.__send__(:remove_const, :Item)
Item = old
[gone, back, miss, saw.cut, Tools::Saw.new.bite, Tools::Saw.new.respond_to?(:cut), Item.new(1, 1).one, Item::Part.new.id]
