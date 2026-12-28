# Base class with subclasses calling a non-overridden method on self and on a typed receiver.
class Base
  def helper(x)
    x + 10
  end

  def run(x)
    helper(x) * 2
  end
end

class SubA < Base
  def tag
    1
  end
end

class SubB < Base
  def tag
    2
  end
end

def call_on_base(flag)
  b = flag ? SubA.new : SubB.new
  b.helper(5)
end

[Base.new.run(1), SubA.new.run(2), SubB.new.run(3), call_on_base(true), call_on_base(false)]
