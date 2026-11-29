class Foo
end
a = Foo.new
def a.two(x, y)
  x + y
end
a.two(1)
