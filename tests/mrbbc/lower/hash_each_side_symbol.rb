# Hash#each_key and each_value with a Symbol's block (&:name): each key or value gets the call
class Item
  attr_reader :n

  def initialize
    @n = 0
  end

  def bump
    @n += 1
  end
end
h = { a: Item.new, b: Item.new }
h.each_value(&:bump)
h.each_value(&:bump)
keys = []
h.each_key(&:to_s).each_key { |k| keys << k }
[h.values.map(&:n), keys]
