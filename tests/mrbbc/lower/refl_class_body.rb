class A
  T = self.is_a?(self.class)
  K = self.class.to_s
  def m
    self.class
  end
end
[A::T, A::K, A.new.m.to_s]
