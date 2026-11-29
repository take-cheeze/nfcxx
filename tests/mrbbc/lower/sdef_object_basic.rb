class Foo
  def hi
    1
  end
end
a = Foo.new
b = Foo.new
def a.hi
  7
end
a.hi + b.hi * 10
