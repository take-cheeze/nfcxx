# Self calls bound direct (--direct-static-sends) across a class hierarchy: a subclass that does not override the name, a
# method of a superclass, and the cases that must still look up.
module Outer
  class Base
    def twice(x)
      x * 2
    end

    def own(x)
      twice(x) + 1
    end
  end

  class Mid < Base
    def inherited(x)
      twice(x) + own(x)
    end
  end
end

class Leaf < Outer::Mid
  def leaf
    inherited(3) + twice(4) + size_of
  end

  def size_of
    7
  end
end

# a module's self call: the includer decides what comes first
module Measured
  def size
    100
  end

  def measure
    size
  end
end

class Plain
  include Measured
end

# two definitions of one name: the receiver's class decides
class Parent
  def who
    1
  end

  def ask
    who
  end
end

class Child < Parent
  def who
    2
  end
end

# a singleton method is a second definition
class Single
  def mine
    3
  end

  def ask_mine
    mine
  end
end

one = Single.new
def one.mine
  4
end

# a subclass that includes a module: the self call keeps the lookup, with the same answer
module Extra
  def extra
    5
  end
end

class Limit
  def bound
    6
  end

  def bounded
    bound
  end
end

class Ranked < Limit
  include Extra
end

own = [Outer::Base.new.own(1), Outer::Mid.new.own(2), Outer::Mid.new.inherited(2), Leaf.new.leaf]
rest = [Plain.new.measure, Parent.new.ask, Child.new.ask, Single.new.ask_mine, one.ask_mine, Limit.new.bounded, Ranked.new.bounded + Ranked.new.extra]
own + rest
