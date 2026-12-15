# self.class where the program defines class on another class: self's method when it has one, else the builtin
class Foo
  def class = 42
  def bar = self.class
end
class Baz
  def bar = self.class
end
class Sub < Foo
  def zz = self.class
end
[Foo.new.bar, Baz.new.bar, Sub.new.zz, Sub.new.bar, Baz.new.bar.name]
