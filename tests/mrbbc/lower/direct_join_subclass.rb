# A conditional between two subclasses' instances: the join is their common
# ancestor, so the send binds to the ancestor's one method of the name.
class Base
  def greet
    1
  end
end

class Left < Base
end

class Right < Base
end

def pick(flag)
  x = flag ? Left.new : Right.new
  x.greet
end

[pick(true), pick(false)]
