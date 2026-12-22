# One explicit-receiver site over many receivers: the class's method, another class's, an object's own singleton method, a core
# value, a class, and a method redefined after the site has cached it.
class Seen
  def tag
    :seen
  end
end

class SeenSub < Seen
end

class Shown
  def tag
    :shown
  end

  def self.tag
    :cls
  end
end

class Integer
  def tag
    :int
  end
end

def tags(list)
  list.map { |o| o.tag }
end

own = Seen.new
def own.tag
  :own
end
list = [Seen.new, Seen.new, own, SeenSub.new, Shown.new, Shown, 3, Seen.new, Seen.new]
first = tags(list)
class Seen
  def tag
    :again
  end
end
class SeenSub
  def tag
    :sub
  end
end
[first, tags(list), tags([Seen.new, Shown.new])]
