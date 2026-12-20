class Bag
  def concat(x) = :bag_concat
  def sort_by = :bag_sort_by
  def delete(x) = :bag_delete
  def divmod(x) = :bag_divmod
  def merge(x) = :bag_merge
  def between?(a, b) = :bag_between
  def times = :bag_times
  def find_index = :bag_find_index
  def finite? = :bag_finite
end
b = Bag.new
a = [1, 2]
[b.concat(1), a.concat([3]), b.sort_by, [3, 1, 2].sort_by { |x| x }, b.delete(1), {a: 1}.delete(:a) { 0 },
 b.divmod(1), 7.divmod(2), b.merge(1), {a: 1}.merge({b: 2}).size, b.between?(1, 2), 2.between?(1, 3),
 b.times, 2.times.to_a, b.find_index, [5, 6].find_index { |x| x == 6 }, b.finite?, 1.5.finite?]
