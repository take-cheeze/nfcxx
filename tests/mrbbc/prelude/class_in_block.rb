# frozen_string_literal: true

# A class in a block is a constant of the block's lexical scope, whatever the block's self is
class Base
  def who = [self.class.name, :base]
end
module Shop
  LIMIT = 3
  1.times do
    class Item < Base
      def limit = LIMIT
    end
  end
end
p Shop::Item.new.who, Shop::Item.new.limit, Shop::Item.superclass
make = lambda do |n|
  class Shop::Order < Base
    SIZE = 4 unless const_defined?(:SIZE, false) # (the lambda runs twice; a constant is set once)
    class Line < Base; def size = [SIZE, self.class.name]; end
    def line = Line.new.size
  end
  Shop::Order.new.line + [n]
end
p make.call(1), make.call(2)
Shop.class_eval do
  class Loose; end
end
p Loose, Shop.const_defined?(:Loose, false)
begin
  [1].each { class Shop::Item < String; end }
rescue TypeError => e
  puts e.message
end
