# block_given? in a block reads the block of the method the block is in (at any depth), false outside a method
class Walker
  def each_twice(items)
    items.map { |x| block_given? ? yield(x) : x }
  end
  def nested(items)
    items.map { |x| [1].map { block_given? }.first }
  end
  def later
    proc { [1].map { block_given? } }
  end
end
TOP = [1].map { block_given? }
class Walker
  IN_BODY = [2].map { block_given? }
end
w = Walker.new
r = [w.each_twice([1, 2]) { |x| x * 10 }, w.each_twice([1, 2]), w.nested([1]) { }, w.nested([1]), TOP, Walker::IN_BODY]
r << w.later { }.call << w.later.call
r
