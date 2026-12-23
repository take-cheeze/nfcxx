# constants a string names: found in the class it is evaluated in (and its ancestors), not only at the top level
LIMIT = :top
module Shop
  OUTER = :outer
  class Base
    INHERITED = :base
  end
  class Item < Base
    LIMIT = 10
    class Row
      def name = "row"
    end
    class << self
      attr_accessor :log
    end
  end
  module Helper
    EMPTY = [].freeze
  end
end
Shop::Item.class_eval("def limit = LIMIT\ndef top = ::LIMIT\ndef row = Row.new.name\ndef inherited = INHERITED")
Shop::Item.class_eval("@log = [self, LIMIT]\n@@shared = 5\ndef shared = @@shared")
Shop::Helper.module_eval("def empty = EMPTY")
Shop::Item.include(Shop::Helper)
class << Shop::Item
  def make = new
end
i = Shop::Item.make
p i.limit, i.top, i.row, i.inherited, i.empty, i.shared
begin
  Shop::Item.class_eval("ADDED = LIMIT")  # a string that defines a constant is no unit
  puts "defined or refused"
rescue NotImplementedError
  puts "defined or refused"
end
