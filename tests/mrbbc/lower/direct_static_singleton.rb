# A singleton method of the same name, defined on one object: the class's self call must see the class's own method.
class DirectSingle
  def k
    1
  end

  def m
    k + 10
  end
end

o = DirectSingle.new
def o.k
  5
end

[DirectSingle.new.m, o.m]
