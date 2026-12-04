module Enumerable
  def bridge_value
    7
  end
end
class Collection
  include Enumerable
end
obj = Collection.new
[obj.bridge_value, obj.is_a?(::Enumerable), Collection.ancestors.include?(Enumerable)]
