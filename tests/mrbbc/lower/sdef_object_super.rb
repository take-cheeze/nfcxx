class Foo
  def v
    2
  end
end
a = Foo.new
def a.v
  super + 40
end
a.v
