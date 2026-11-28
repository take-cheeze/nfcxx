class A
end
class B < A
  def kind
    self.is_a?(A)
  end
end
class C
end
module M
end
x = B.new
r = [x.is_a?(A), x.is_a?(B), x.is_a?(C), A.new.is_a?(B), x.kind_of?(A), x.is_a?(M), x.is_a?(x.class),
 A.is_a?(A.class), A.is_a?(M), B.is_a?(B.class), 1.is_a?(1.class), 1.is_a?(A), nil.is_a?(nil.class),
 "s".is_a?("s".class), [].kind_of?([].class), x.kind_of?(x.class.superclass), B.new.is_a?(C), M.is_a?(M), x.kind]
r
