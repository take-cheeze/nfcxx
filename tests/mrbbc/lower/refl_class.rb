class A
end
class B < A
  def k
    self.class
  end
end
x = B.new
r = [x.class.to_s, x.class.superclass.to_s, x.k.to_s, x.class == B, B.class.to_s, B.class.superclass.to_s,
 1.class.to_s, 1.class.superclass.to_s, nil.class.to_s, "s".class.to_s, [].class.to_s, {}.class.to_s,
 :a.class.to_s, true.class.to_s, false.class.to_s, Object.superclass.to_s, A.new.class == A]
r
