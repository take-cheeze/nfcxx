# TYPE_FLOW, RUNTIME_READERS: readers of names known at run time, made in a class's body, leave type flow on. A call with no
# argument on a receiver that may be of that class gives anything (Conf's beta is the reader, pick's receiver is a Conf or
# an Other), and an Array stored in such a class's variable is one the reader hands out (c.alpha).
class Conf
  NAMES = [:alpha, :beta]
  NAMES.each { |n| attr_reader n }
  def initialize
    @alpha = [1, 2]
    @beta = 3
  end
  def beta2 = beta + 1
  def total
    t = 0
    @alpha.each { |e| t += e }
    t
  end
end
class Other
  def alpha = 7
  def beta = 1
  def gamma = beta + 1
end
def pick(o) = o.alpha
c = Conf.new
c.alpha << 2.5
out = [c.total, c.beta2, pick(c).size, pick(Other.new) + 1, Other.new.gamma, c.beta + 0.5]
p out
