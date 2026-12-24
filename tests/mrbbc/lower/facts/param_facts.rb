# PARAM_FACTS: what every call of a method's name in the program passes gives its parameters' facts, and an attribute's reader
# the facts of what initialize and every call of the writer assign.
class Rng
  attr_reader :n
  def initialize(n) = @n = [n]
end

class State
  attr_accessor :rng, :seen, :free
  def initialize(n)
    @rng = Rng.new(n)
    @seen = [n]
    @free = 1
  end
end

def total(s, k) = s.rng.n.size + s.seen.size + k
def mixed(s) = s.to_s
def named(s) = s.rng

s = State.new(3)
s.rng = Rng.new(4)
s.free = nil
p total(s, 1), mixed(s).size > 0, mixed(2), named(s).n, s.free
p [s].map(&method(:named)).size
