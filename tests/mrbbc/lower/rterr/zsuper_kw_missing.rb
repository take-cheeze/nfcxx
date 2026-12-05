# A zsuper of a method with keyword parameters: mruby 4.0 passes the keyword hash as the parameters left it (the keywords
# the method took are not in it), so the superclass method misses the keyword it requires.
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
