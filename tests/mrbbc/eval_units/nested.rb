# module_eval of a String on a nested constant, the value of the call, a string with a class-level call, and generated names
module Shop
  class Item
    attr_reader :price
    def initialize(price) = @price = price
  end
end
r = Shop::Item.module_eval("def double = price * 2")
Shop::Item.class_eval "attr_writer :price; private def secret = 42; public"
%i[tax tip].each do |kind|
  Shop::Item.class_eval("def with_#{kind}(rate) = price + price * rate / 100")
end
item = Shop::Item.new(200)
item.price = 100
puts r.inspect, item.double, item.with_tax(10), item.with_tip(5)
puts Shop::Item.private_instance_methods(false).sort.inspect # (their order is not specified)
