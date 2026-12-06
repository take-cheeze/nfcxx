# A blockless each_with_index (and to_enum of a method that yields several values) is an Enumerator whose each yields
# several values per element: map, flat_map, each, filter_map, find_index, count, all?, any?, none?, take_while and uniq
# hand them to the block as several (|x| gets the element, |*x| all of them, a lambda checks the count), where select,
# find, sort_by, each_with_object, ... hand the [element, index] pair as one. The reference is CRuby
# (enum_multi_values.want): mruby yields the pair as several values to select and find too.
class Pairs
  def each
    yield 1, 2
    yield 3, 4
    :done
  end

  def firsts = to_enum(:each).map { |x| x }
  def all = to_enum(:each).map { |*x| x }
  def sums = to_enum(:each).map { |a, b| a + b }
  def listed = to_enum(:each).to_a
end

a = %w[x y]
r = []
r << a.each_with_index.map { |x| x }
r << a.each_with_index.map { |x, i| [x, i] }
r << a.each_with_index.map { |*x| x }
r << a.each_with_index.map { |x, *rest| [x, rest] }
r << a.each_with_index.map { |x = 9| x }
r << a.each_with_index.to_a
r << a.each_with_index.to_a.map { |x| x }
r << a.each_with_index.select { |x| x == "x" }
r << a.each_with_index.select { |x, i| i == 1 }
r << a.each_with_index.reject { |x| x[1] == 0 }
r << a.each_with_index.find { |x| x[1] == 1 }
r << a.each_with_index.flat_map { |x| x }
r << a.each_with_index.filter_map { |x| x * 2 }
r << a.each_with_index.each_with_object([]) { |x, acc| acc << x }
r << a.each_with_index.sort_by { |x| -x[1] }
r << a.each_with_index.group_by { |x| x[0] }
r << a.each_with_index.to_h
r << a.each_with_index.first
r << a.each_with_index.count { |x| x == "x" }
r << a.each_with_index.find_index { |x| x == "y" }
r << a.each_with_index.any? { |x| x == "y" }
r << a.each_with_index.all? { |x| x.is_a?(String) }
r << a.each_with_index.none? { |x| x.is_a?(Array) }
r << a.each_with_index.take_while { |x| x == "x" }
r << a.each_with_index.uniq { |x| x.size }
acc = []
r << a.each_with_index.each { |x| acc << x } << acc
r << a.each_with_index.map(&->(x, i) { "#{x}#{i}" })
r << a.each_with_index.each_with_index.map { |x| x }
r << { k: 1, j: 2 }.each_with_index.map { |x| x }
r << { k: 1, j: 2 }.each_with_index.map { |(k, v), i| [k, v, i] }
r << (1..3).each_with_index.map { |x, i| x * i }
r << (1..3).each_with_index.map { |x| x }
r << a.each_with_index.map { |x| break x * 3 }
r << a.map.with_index { |x| x } << a.map.with_index { |*x| x }
r << a.each_slice(1).map { |x| x }
p = Pairs.new
r << p.firsts << p.all << p.sums << p.listed
r
