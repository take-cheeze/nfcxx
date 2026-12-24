# The methods of a removed class read the constants of their own class, not of a new class that took the name: directly, in a
# block, in a class method, in a nested class, and when the name is given to a Class.new
$out = []
def note(*v) = $out << v

class Item
  LIMIT = 3
  NAMES = %w[a b].freeze
  class Part
    SIZE = 1
    def info = [SIZE, LIMIT, NAMES]
  end
  module Deep
    class Leaf
      def info = [LIMIT, Part.new.info]
    end
  end
  class << self
    HIDDEN = :old_hidden
    def make = [LIMIT, HIDDEN, new.class.equal?(self)]
    def part = Part.new
  end
  def self.limit = LIMIT
  def one = LIMIT
  def each_name = NAMES.map { |n| [n, LIMIT] }
  def lazy = -> { [LIMIT, Part::SIZE] }
  def only_old = OLD_ONLY
  OLD_ONLY = :only
  def leaf = Deep::Leaf.new
  def me = Item
  def set = LIMIT.is_a?(Integer)
end
x = Item.new
part = Item::Part.new
leaf = x.leaf
lazy = x.lazy
note x.one, x.each_name, Item.make, Item.limit, part.info, leaf.info, lazy.call, x.only_old
old = Object.__send__(:remove_const, :Item)
note x.one, x.each_name, old.make, old.limit, part.info, leaf.info, lazy.call, x.only_old
class Item
  LIMIT = 40
  NAMES = %w[z].freeze
  class Part
    SIZE = 10
    def info = [:new, SIZE, LIMIT]
  end
  class << self
    HIDDEN = :new_hidden
    def make = [LIMIT, HIDDEN, new.class.equal?(self)]
  end
  def one = LIMIT
  def each_name = NAMES.map { |n| [n, LIMIT] }
end
y = Item.new
note x.one, x.each_name, old.make, old.limit, part.info, leaf.info, lazy.call, x.only_old, old.part.info, x.set
note y.one, y.each_name, Item.make, Item::Part.new.info, x.me.equal?(Item), old.equal?(Item)

# a body that reopens a class reads the class it opened
class Item
  EXTRA = 5
  def extra = [EXTRA, LIMIT]
end
note y.extra

third = Object.__send__(:remove_const, :Item)
Item = Class.new do
  def one = 0
end
Item::LIMIT = 400
note x.one, y.one, Item.new.one, y.extra, third::LIMIT, part.info

# an outer class or module removed: the scopes inside keep both of theirs
module Shop
  RATE = 2
  class Till
    FEE = 1
    def total(n) = n * RATE + FEE
    def missing = NO_SUCH
  end
end
t = Shop::Till.new
was = Object.__send__(:remove_const, :Shop)
module Shop
  RATE = 20
  class Till
    FEE = 10
    def total(n) = n * RATE + FEE
  end
end
none = begin
  t.missing
rescue NameError => e
  e.class
end
note t.total(1), Shop::Till.new.total(1), was::Till.new.total(1), none, was::RATE

# inherited constants
class Base
  KIND = :base
end
class Kid < Base
  def kind = [KIND, TOP]
end
TOP = :top
k = Kid.new
Object.__send__(:remove_const, :Kid)
class Kid
  KIND = :other
  TOP = :inner
  def kind = [KIND, TOP]
end
note k.kind, Kid.new.kind

$out.map(&:inspect).join("\n")
