# a computed name of a core method that the runtime's tables do not have, also where a class of the program defines the name
class Settings
  def merge(other) = [:merged, other]
  def fetch(key, fallback = nil) = [key, fallback]
  def each_slice(size) = yield(size)
end
p [{a: 1}, {b: 2}, {a: 3}].reduce(:merge)
p [{a: 1}, {b: 2}].inject({c: 0}, :merge)
p [Settings.new, 5].reduce(:merge)
p [[1], [2], [3]].inject(:concat)
p([[1, 2], [2, 3]].reduce(:&), [[1, 2], [2, 3]].reduce(:|), [[1], [2]].reduce(:+))
p(%w[a b].inject(:+), [1.5, 2].reduce(:*), [5, 3].inject(:-))
p({a: 1}.__send__([:merge, :x][0], {b: 1}), {a: 1}.__send__([:fetch, :x][0], :z, 9), Settings.new.send([:fetch, :x][0], 1, 2))
name = %i[transform_values each_slice].first
p({a: 1}.send(name) { |v| v + 1 })
begin
  {a: 1}.__send__([:nosuch, :x][0], 1)
rescue NoMethodError => e
  puts e.class
end
