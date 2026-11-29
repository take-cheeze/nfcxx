class A
  def self.k
    100
  end
end
class B < A
  def self.k
    super + 10
  end
end
class C < B
  def self.k
    super + 1
  end
end
C.k
