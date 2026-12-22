# alias_method of two literal names leaves the class facts on: a receiver proved an instance of a class is sent a name that
# alias_method makes, replaces (on the class, a subclass or an included module) or gives another result class.
module FactMix
  def mixed
    :mix
  end

  def mixed_old
    "old"
  end
  alias_method :mixed, :mixed_old
end

class FactBase
  include FactMix
  def initialize(n)
    @n = n
  end

  def size
    @n
  end

  def text
    @n.to_s
  end
  alias_method :label, :text

  def again
    1
  end

  def again_text
    "again"
  end
  alias_method :again, :again_text

  def grown
    FactBase.new(@n + 1)
  end
end

class FactSub < FactBase
  def other_size
    [@n]
  end
  alias_method :size, :other_size
  alias_method :text, :size
end

class FactUse
  def run
    a = FactBase.new(3)
    b = FactSub.new(4)
    [a.size + 1, a.text + "!", a.label + "?", a.again + ".", a.mixed + ",", a.grown.size, b.size, b.text, b.label,
     b.grown.text, pick(a), pick(b)]
  end

  def pick(x)
    x.size
  end
end

FactUse.new.run
