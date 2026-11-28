class A
  def hi
    1
  end
  def who
    [1].map { |x| self.class.to_s }.first
  end
end
class B < A
end
class C < B
  def ok
    self.is_a?(B)
  end
end
def top
  2
end
c = C.new
r = [c.is_a?(A), c.is_a?(B), c.is_a?(C), c.respond_to?(:hi), c.respond_to?("top"), c.ok, c.who,
 B.new.respond_to?(:hi), C.superclass.superclass == A, c.class.superclass.class == c.class.class, c.frozen?]
r
