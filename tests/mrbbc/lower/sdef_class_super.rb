class Base
  def self.label(n)
    n * 5
  end
end
class Sub < Base
  def self.label(n)
    super + 1
  end
end
Sub.label(3)
