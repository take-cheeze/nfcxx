class Foo
  def hi
    1
  end
end
a = Foo.new
def a.hi
  2
end
def a.hi
  3
end
a.hi
