class Fwd
  def initialize(t) = @t = t
  ruby2_keywords def pass(*args, &blk) = @t.call(*args, &blk)
  r = ruby2_keywords(:pass)
  RES = r
  class << self
    ruby2_keywords def make(*a) = new(*a)
  end
end
[Fwd.make(proc { |*a| a }).pass(1, 2), Fwd::RES]
