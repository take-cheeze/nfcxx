# Self-calls inside a module bind directly when every including class resolves to the same method,
# and stay dynamic when an includer overrides the callee.
module UniformMod
  def helper(x)
    x * 3
  end

  def go(x)
    helper(x) + 1
  end
end

class UniformA
  include UniformMod
end

class UniformB
  include UniformMod
end

module OverMod
  def val
    10
  end

  def read_val
    val + 5
  end
end

class OverBase
  include OverMod
end

class OverSub < OverBase
  def val
    100
  end
end

[UniformA.new.go(4), UniformB.new.go(5), OverBase.new.read_val, OverSub.new.read_val]
