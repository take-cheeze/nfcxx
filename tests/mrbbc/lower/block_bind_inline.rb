# A block with only required parameters binds its arguments in place when it is given as many; any other count (an Array
# to spread, a short or long yield) binds in the runtime as before.
def one = yield(1)
def two = yield(1, 2)
def three = yield(1, 2, 3)
def pair = yield([4, 5])
def none = yield
r = []
r << one { |a| a } << two { |a, b| [a, b] } << three { |a, b, c| [a, b, c] }
r << one { |a, b| [a, b] } << two { |a| a } << three { |a, b| [a, b] } << two { |a, b, c| [a, b, c] }
r << pair { |a| a } << pair { |a, b| [a, b] } << pair { |a, b, c| [a, b, c] } << none { |a| a } << none { 7 }
r << [[1, 2], [3, 4]].map { |a, b| a + b } << [[1, 2], [3, 4]].map { |a| a } << [1, 2].each_with_index.map { |v, i| v * i }
r << { a: 1 }.map { |k, v| [k, v] } << { a: 1 }.map { |kv| kv } << [5, 6].each_with_object([]) { |v, acc| acc << v }
f = ->(a, b) { a - b }
g = proc { |a, b| [a, b] }
r << f.call(5, 2) << g.call(1) << g.call(1, 2, 3) << g.call([8, 9]) << [3, 4].inject { |s, v| s + v }
r
