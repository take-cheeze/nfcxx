def foo
  5
end
class Sub
  def self.foo
    super + 1
  end
end
Sub.foo
