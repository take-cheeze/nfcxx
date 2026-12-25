# reject and select without a block, of a name the program defines too, as the last call of a rescue region
class Kept
  def initialize(list) = @list = list
  def reject = [:own, @list.size]
  def select = raise(IndexError, "own select")
end
def try_reject(o)
  o.reject
rescue NoMethodError => e
  e.class
end
def try_select(o)
  o.select
rescue IndexError => e
  e.message
end
[try_reject(Kept.new([1, 2])), try_select(Kept.new([])), try_reject([1, 2, 3]).to_a, try_select([1, 2, 3]).to_a, try_reject(5)]
