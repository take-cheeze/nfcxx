# An exact instance (a Class#new result) binds the one method of the name on
# its class's chain, even when another class defines the same name; a
# subclass instance takes the subclass's override.
class Base
  def greet
    1
  end
end

class Other
  def greet
    2
  end
end

class Sub < Base
  def greet
    3
  end
end

def pick_new(flag)
  x = flag ? Base.new : Other.new
  x.greet
end

[Base.new.greet, Sub.new.greet, pick_new(true), pick_new(false)]
