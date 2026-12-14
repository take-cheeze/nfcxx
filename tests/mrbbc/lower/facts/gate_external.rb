# The gate refuses a class with an external superclass (ExternalNative is not a program class or a core class), so its
# body's self is no fact; the program's own classes keep theirs.
class Root
  def go
    helper
  end

  def helper
    1
  end
end

class Ext < ExternalNative
  def go
    helper
  end
end

class Kid < Root
  def go
    helper
  end
end

Root.new.go
