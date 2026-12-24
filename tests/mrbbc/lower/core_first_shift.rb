# CORE_FIRST at a send the program's own `<<` could be specialized for: every kind of receiver and argument
class Log
  def initialize = @l = []
  def <<(m)
    @l << m
    self
  end
  attr_reader :l
end
def put(to, v) = to << v
out = []
log = Log.new
log << "a" << 1 << 2.5
out << put(log, 3).l << put([1], 2) << put([1.5], 2.5) << put(+"s", "t") << put(1, 4) << put(+"s", 65)
f = 0.5
arr = []
arr << f << f * 2 << 7
out << arr
out
