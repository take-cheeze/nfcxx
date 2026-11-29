public
def exposed(n)
  n + 1
end
private
def hidden
  8
end
class VisibilityObject
end
[VisibilityObject.new.exposed(3), 1.exposed(4), nil.exposed(5), hidden, exposed(6)]
