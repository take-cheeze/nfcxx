# A subclass overrides the method the superclass's method calls on self: the call must dispatch to the override.
class DirectBase
  def twice(x)
    x * 2
  end

  def run(x)
    twice(x) + 1
  end
end

class DirectOver < DirectBase
  def twice(x)
    x * 3
  end
end

[DirectBase.new.run(5), DirectOver.new.run(5)]
