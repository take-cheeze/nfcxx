# The gate accepts a hierarchy the program states alone: every superclass is a program class, or Object.
class Root
  def go
    tag_of
  end

  def tag_of
    1
  end
end

class Mid < Root; end

class Leaf < Mid
  def go
    tag_of
  end
end

Leaf.new.go
