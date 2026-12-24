# PARAM_FACTS: a name made at run time may call any method, so nothing is proved (param_facts.rb).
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
p [s].map { |x| x.send("se#{"en"}".to_sym) }.size
