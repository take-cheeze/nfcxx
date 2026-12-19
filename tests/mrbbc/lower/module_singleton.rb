# MODULE_SINGLETON: a send to a constant module or class runs its one `def self.name` with no lookup
module Codec
  def self.field(a, b = 2) = a + b
  def self.tag = "codec"
end
module Codec
  def self.wrap(x) = [tag, field(x)]
end
class Row
  def self.blank = "row"
  def self.make(n) = "#{blank} #{n}"
end
class Cell < Row
  def self.blank = "cell"
end
class Line < Row
end
class Base
  def self.limit = 1
end
class Sub < Base
  class << self
    attr_accessor :limit
  end
end
class Other
  def field(a) = -a
  def blank = "other"
end
def run
  puts Codec.field(1), Codec.field(1, 5), Codec.tag
  puts Codec.wrap(3).join(",")
  puts Row.blank, Cell.blank, Line.blank
  puts Row.make(1), Cell.make(2), Line.make(3)
  Sub.limit = 9
  puts Base.limit, Sub.limit
  puts Other.new.field(4), Other.new.blank
end
run
