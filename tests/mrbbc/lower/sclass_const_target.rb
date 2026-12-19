# `class << Const` at the top level: a constant of that class's singleton class, read by the body's methods; an empty body
class Foo; end
class << Foo
  ZO = [1, 2, 3].freeze
  def zo; ZO; end
end
class << Foo; end
Foo.zo[1]
