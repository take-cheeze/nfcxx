class Foo
end
a = Foo.new
def a.x
  1
end
def a.y
  x + 10
end
a.y
