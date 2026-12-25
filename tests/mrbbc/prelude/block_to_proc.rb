# &obj of an object with its own to_proc, given to builtins and to the program's methods
class Adder
  def initialize(n) = @n = n
  def to_proc = (n = @n; proc { |x, y = 0| x + y + n })
end
class Bad; def to_proc = 1; end
def taken(&b) = b
def yielder = yield(1)
def given = block_given?
add = Adder.new(10)
p [1, 2].map(&add), [1, 2].each_with_index.map(&add), {a: 1}.size
p yielder(&add), taken(&add).class, taken(&add).call(1), given(&add), given(&nil)
p [3, 1].sort_by(&add), [1, 2].inject(&add), (1..3).map(&add), [1].each_with_object(5, &add)
begin
  [1].each(&Bad.new)
rescue TypeError => e
  puts e.message
end
begin
  yielder(&Object.new)
rescue TypeError => e
  p e.class
end
