# A super to the core class's own map, []= or to_i does not keep the program from defining a method of that name at run time
# (delegate.rb's DelegateClass beside a subclass of Array and a prepended module)
class Rows < Array
  def map(&blk) = super.reverse
  def []=(k, v)
    super(k, v + 1)
  end
end
module Watch
  def delete(k)
    super
  end
end
class Table < Hash
  include Watch
end
rows = Rows.new([1, 2, 3])
rows[0] = 5
p rows.map { |x| x * 2 }
t = Table.new
t[:a] = 1
p t.delete(:a), t.size
class Forward
  def initialize(to) = @to = to
  %w[map []= to_i delete].each do |name|
    define_method(name) { |*a, &b| [name, @to.__send__(name, *a, &b)] }
  end
end
p Forward.new([1, 2]).map { |x| x + 1 }, Forward.new("12").to_i, Forward.new({ a: 1 }).delete(:a)
