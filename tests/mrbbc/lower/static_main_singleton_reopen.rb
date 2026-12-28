# Static method resolution in Kind::Main (MODULE_SINGLETON + RECV_GUARD) and esc-guarded RECV_GUARD,
# plus a reopened class in Kind::Main that breaks the single-opening assumption.
class Single
  def self.val
    10
  end
end

class Box
  def initialize(x)
    @x = x
  end
  def get
    @x
  end
end

def read_two(b)
  "#{b.get}:#{b.get}"
end

class Reopened
  def self.val
    1
  end
  def inst
    10
  end
end

r = []
r << Single.val
b = Box.new(7)
r << b.get
r << read_two(b)

# Before reopening: must see the first definitions, not the later ones
ro = Reopened.new
r << Reopened.val
r << ro.inst

class Reopened
  def self.val
    2
  end
  def inst
    20
  end
end

r << Reopened.val
r << ro.inst
r
