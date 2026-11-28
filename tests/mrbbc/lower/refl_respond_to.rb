class A
  def hi
    1
  end
  def attr_name
    2
  end
end
def top
  3
end
a = A.new
r = [a.respond_to?(:hi), a.respond_to?(:attr_name), a.respond_to?(:top), 1.respond_to?(:top), A.respond_to?(:top),
 A.new.respond_to?(:hi)]
r
