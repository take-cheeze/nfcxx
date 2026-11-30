class MetaPrivImpl
  def self.m
    1
  end
  def self.n
    2
  end
  private_class_method :m, "n"
end
[MetaPrivImpl.send(:m), MetaPrivImpl.send(:n)]
