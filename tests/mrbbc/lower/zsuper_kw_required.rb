# A zsuper of a method that took a keyword the superclass method requires: the keyword is passed. mruby raises missing keyword.
class Base
  def f(a, k:)
    a
  end
end
class Kid < Base
  def f(a, k: 1, **o)
    super
  end
end
Kid.new.f(1, k: 2)
